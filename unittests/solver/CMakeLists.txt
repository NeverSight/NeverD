add_neverd_unittest(NeverDSolverTests
  BitBlastArithTests.cpp
  BitBlasterTests.cpp
  BitVectorSolverTests.cpp
  ConstraintSolverTests.cpp
  CnfEncoderTests.cpp
  SatSolverTests.cpp
  Z3SolverTests.cpp
  Z3DifferentialTests.cpp

  LINK_COMPONENTS Solver
)

target_include_directories(NeverDSolverTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/solver/bv
)

if(NEVERD_ENABLE_Z3)
  target_compile_definitions(NeverDSolverTests PRIVATE NEVERD_Z3_ORACLE=1)
  target_link_libraries(NeverDSolverTests PRIVATE NeverDZ3)
endif()
