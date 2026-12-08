add_neverd_unittest(NeverDLibCTests
  LibCNamesTests.cpp
  LibCUnwindTests.cpp

  LINK_COMPONENTS LibC Loader
)

target_include_directories(NeverDLibCTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
)
