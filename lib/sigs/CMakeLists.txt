include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDChecksum.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDJson.cmake")
neverd_add_checksum()

add_neverd_component_library(NeverDSigs
  LibraryFeature.cpp
  LibraryRecognition.cpp
  LibraryByteRecognition.cpp
  PatternGenerator.cpp
  VTableEvidence.cpp
  RuntimePointerEvidence.cpp
  PatternParser.cpp
  SignatureCache.cpp
  SignatureDB.cpp
  SignatureDataContext.cpp
  SignatureVTableContext.cpp
  SignatureRuntimePointerContext.cpp
  SignatureCodeLayoutContext.cpp
  CodeLayoutEvidence.cpp
  SignatureInstall.cpp
  SignatureMatcher.cpp
  X86/X86ReferenceBoundary.cpp

  LINK_COMPONENTS
  Loader

  LINK_LIBS
  NeverDChecksum
  nlohmann_json::nlohmann_json
)
target_link_libraries(NeverDSigs PUBLIC NeverDChecksum)
if(APPLE)
  target_link_libraries(NeverDSigs PRIVATE "-framework Security" "-framework CoreFoundation")
endif()
