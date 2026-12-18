# These native/C differential cases repeatedly invoke external compilers.
# Keep the normal per-case deadline and full matrix, without competing CTest
# compilation workloads. Apply after PRE_TEST GoogleTest discovery.
foreach(_neverd_fp_state_test IN LISTS NeverDX86FPStateAccuracyTests_TESTS)
  if(_neverd_fp_state_test MATCHES "^X86FPStateAccuracy\\.")
    set_tests_properties("${_neverd_fp_state_test}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
foreach(_neverd_fp_state_test IN LISTS NeverDX86FPConversionAccuracyTests_TESTS)
  if(_neverd_fp_state_test MATCHES "^X86FPConversionExecution\\.")
    set_tests_properties("${_neverd_fp_state_test}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
unset(_neverd_fp_state_test)
foreach(_neverd_fp_round_test IN LISTS NeverDX86FPRoundAccuracyTests_TESTS)
  if(_neverd_fp_round_test MATCHES "^X86FPRoundAccuracy\\.")
    set_tests_properties("${_neverd_fp_round_test}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
unset(_neverd_fp_round_test)
foreach(_neverd_fp_approx_test IN LISTS NeverDX86FPApprox12AccuracyTests_TESTS)
  if(_neverd_fp_approx_test MATCHES "^X86FPApprox12Accuracy\\.")
    set_tests_properties("${_neverd_fp_approx_test}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
unset(_neverd_fp_approx_test)

# These alias and horizontal cases each build several comparison programs.
foreach(_neverd_fp_case IN LISTS NeverDX86FPArithStateAccuracyTests_TESTS
                                 NeverDX86FPFmaStateAccuracyTests_TESTS)
  if(_neverd_fp_case MATCHES "^X86FPArithAliasAccuracy\\." OR
     _neverd_fp_case STREQUAL "X86FPArithFixture.DiscardedHorizontalResultsRetainMXCSR" OR
     _neverd_fp_case STREQUAL "X86FPArithFixture.HorizontalSource1SurvivesDestinationRHSAlias" OR
     _neverd_fp_case STREQUAL "X86FPFmaVectorFixture.PhysicalSourcesRetainDestinationAliases")
    set_tests_properties("${_neverd_fp_case}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
unset(_neverd_fp_case)
