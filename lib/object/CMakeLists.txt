add_neverd_component_library(NeverDObjectInspector
  ObjectInspector.cpp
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
  ../loader/Vita/VitaInspector.cpp
  ../loader/XBE/XboxDiscInspector.cpp
  LINK_COMPONENTS Loader Patch
)
target_compile_definitions(NeverDObjectInspector PRIVATE
  NEVERD_INSPECTOR_WEB=$<BOOL:${NEVERD_ENABLE_WEB_ANALYSIS}>
  NEVERD_INSPECTOR_JS=$<BOOL:${NEVERD_ENABLE_WEB_JAVASCRIPT}>
  NEVERD_INSPECTOR_ASAR=$<BOOL:${NEVERD_ENABLE_WEB_ASAR}>
)
