# Both C routes build the large graph at O0 and O2. Each compiler invocation
# has 180 seconds and each program has 10. Allow 20 seconds for rendering.
foreach(_neverd_graph_test IN LISTS NeverDMedMutableSourceTests_TESTS)
  if(_neverd_graph_test STREQUAL "MedMutableSource.LargeNarrowGraphsKeepExactRuntimeValues")
    set_tests_properties("${_neverd_graph_test}" PROPERTIES TIMEOUT 780)
  endif()
endforeach()
unset(_neverd_graph_test)
