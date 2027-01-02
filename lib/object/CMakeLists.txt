add_neverd_component_library(NeverDObjectInspector
  ObjectInspector.cpp
  UnrealBuildIdentity.cpp
  UnrealInspector.cpp
  ObjectEditor.cpp
  PlayStationMedia.cpp
  PlayStationPackages.cpp
  ../loader/Apple/Img4Inspector.cpp
  ../loader/COFF/COFFInspector.cpp
  ../loader/COFF/PEResources.cpp
  ../loader/ELF/ELFInspector.cpp
  ../loader/ELF/SBFInspector.cpp
  ../loader/EVM/EVMInspector.cpp
  ../loader/ISO/ISOInspector.cpp
  ../loader/MachO/MachOInspector.cpp
  ../loader/RPX/RPXInspector.cpp
  ../loader/Raw/GameBoyAdvanceInspector.cpp
  ../loader/Vita/VitaInspector.cpp
  ../loader/XBE/XboxDiscInspector.cpp
  LINK_COMPONENTS Loader Patch
)
target_compile_definitions(NeverDObjectInspector PRIVATE
  NEVERD_INSPECTOR_WEB=$<BOOL:${NEVERD_ENABLE_WEB_ANALYSIS}>
  NEVERD_INSPECTOR_JS=$<BOOL:${NEVERD_ENABLE_WEB_JAVASCRIPT}>
  NEVERD_INSPECTOR_ASAR=$<BOOL:${NEVERD_ENABLE_WEB_ASAR}>
)

# Build in the two small metadata tables, including for offline workers and
# desktop bundles without installed PAT packs. Keep source-only builds usable.
set(unreal_db "${CMAKE_CURRENT_SOURCE_DIR}/../../signatures/engines/unreal")
if(EXISTS "${unreal_db}/serialization.json" OR EXISTS "${unreal_db}/fingerprints.json")
  set(unreal_inc "${CMAKE_CURRENT_BINARY_DIR}/UnrealDatabase.inc")
  set(unreal_generator "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/generate_unreal_database.py")
  set(unreal_inputs "${unreal_generator}" "${unreal_db}/serialization.json" "${unreal_db}/fingerprints.json")
  if(EXISTS "${unreal_db}/symbols.json")
    list(APPEND unreal_inputs "${unreal_db}/symbols.json")
  endif()
  add_custom_command(OUTPUT "${unreal_inc}"
    COMMAND "${Python3_EXECUTABLE}" "${unreal_generator}" "${unreal_db}" "${unreal_inc}"
    DEPENDS ${unreal_inputs}
    VERBATIM)
  target_sources(NeverDObjectInspector PRIVATE "${unreal_inc}")
  target_include_directories(NeverDObjectInspector PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(NeverDObjectInspector PRIVATE NEVERD_UNREAL_DATABASE=1)
endif()
