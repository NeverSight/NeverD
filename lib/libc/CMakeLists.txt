add_neverd_component_library(NeverDLibC
  LibCCallTraits.cpp
  LibCNames.cpp
  LibCUnwind.cpp
  LibCVariant.cpp
  MinGWHeaderFunctions.cpp
  WindowsPrintf.cpp

  # No-return target lookup uses BinaryImage import-thunk decoding.
  LINK_COMPONENTS
  Loader
)
