include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDJson.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDChecksum.cmake")
neverd_add_checksum()

add_library(NeverDUpdate STATIC
  InstallMode.cpp
  PortableApply.cpp
  ReleaseVersion.cpp
  Sha256.cpp
  UpdateCheck.cpp
  UpdateManifest.cpp
)
target_include_directories(NeverDUpdate PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_compile_features(NeverDUpdate PUBLIC cxx_std_20)
target_link_libraries(NeverDUpdate PUBLIC nlohmann_json::nlohmann_json
                                         NeverDChecksum)
set_target_properties(NeverDUpdate PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  FOLDER "NeverD/Libraries")
