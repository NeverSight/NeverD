add_neverd_unittest(NeverDRawISATests
  RawISATests.cpp

  LINK_COMPONENTS
  Loader
  Support
)

add_neverd_unittest(NeverDGameBoyAdvanceTests
  GameBoyAdvanceTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDCortexMLoadTests
  CortexMLoadTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDPEDispatchTableTests
  PEDispatchTableTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDNativeBufferTests
  AArch64LinuxGuestTests.cpp
  NativeBufferTests.cpp
  FileBufferTests.cpp
  LinuxBootTests.cpp
  LinuxKernelExportTests.cpp
  LoadCancellationTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDLinkerThunkTests
  LinkerThunkTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDMachOStubRunTests
  MachOStubRunTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDMachOFilesetTests
  MachOFilesetTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDStaticSymbolTableTests
  StaticSymbolTableTests.cpp
  ELFSymbolCollectorTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDReadOnlyBytesTests
  ReadOnlyBytesTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDPEHeaderMappingTests
  PEHeaderMappingTests.cpp
  PEHybridTests.cpp
  LINK_COMPONENTS Loader Support
)
# The hybrid images are built by Clang and lld-link when both are present.
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDPEHeaderMappingTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDIDADatabaseTests
  IDADatabaseTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDWasmModuleTests
  WasmCodeTests.cpp
  WasmModuleTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDNEModuleTests
  NECodeTests.cpp
  NEModuleTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDXBEModuleTests
  PSXDiscTests.cpp
  PSXExecutableTests.cpp
  RPXModuleTests.cpp
  VitaModuleTests.cpp
  ELFSectionTableTests.cpp
  ESPAppImageTests.cpp
  StaticLibraryTests.cpp
  XBEModuleTests.cpp
  XboxDiscTests.cpp
  LINK_COMPONENTS Fast Loader Support
  LINK_LIBS LLVMObjectYAML ZLIB::ZLIB
)

add_neverd_unittest(NeverDCILMetadataTests
  CILCodeTests.cpp
  CILMetadataTests.cpp
  LINK_COMPONENTS Loader Support
)
