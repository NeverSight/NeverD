add_neverd_unittest(NeverDFastDecompileTests
  FastAArch64Tests.cpp
  FastARMTests.cpp
  FastAVRTests.cpp
  FastBytecodeTests.cpp
  FastCallArgumentTests.cpp
  FastDecompileTests.cpp
  FastDivisionTests.cpp
  FastFixedAddressTests.cpp
  FastFloatTests.cpp
  FastFrameRoomTests.cpp
  FastHybridTests.cpp
  FastJumpTableTests.cpp
  FastLeavingJumpTests.cpp
  FastMIPSTests.cpp
  FastPowerPCTests.cpp
  FastParameterTests.cpp
  FastPartialWriteTests.cpp
  FastPrototypeTests.cpp
  FastResultBytesTests.cpp
  FastResultTests.cpp
  FastRISCVTests.cpp
  FastSPARCTests.cpp
  FastSystemInstructionTests.cpp
  FastTestImage.cpp
  FastTextStoreTests.cpp
  FastX86ElementTests.cpp
  FastX86Tests.cpp
  FastX86VectorTests.cpp
  FastXtensaTests.cpp
  FastX86WindowsTests.cpp
  LINK_COMPONENTS Fast
)
# The ARM64EC images are built by Clang and lld-link when both are present.
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDFastDecompileTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()
