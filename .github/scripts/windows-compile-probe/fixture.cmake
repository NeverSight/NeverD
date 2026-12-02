function(measure_semantic_fixture_header)
  if(NEVERD_MEASURE_SEMANTIC_PCH AND TARGET NeverDSemanticTests)
    target_precompile_headers(NeverDSemanticTests PRIVATE
      "${CMAKE_SOURCE_DIR}/unittests/semantic/SemanticRoundTripFixture.h")
  endif()
endfunction()
cmake_language(DEFER CALL measure_semantic_fixture_header)
