add_neverd_unittest(NeverDObjectInspectorTests
  ObjectInspectorTests.cpp
  LINK_COMPONENTS ObjectInspector
)
# The PE resources are compiled by llvm-rc and linked by lld-link, which come
# with the test Clang, when present.
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDObjectInspectorTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()
