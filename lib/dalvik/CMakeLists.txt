include(${CMAKE_SOURCE_DIR}/cmake/NeverDZlib.cmake)
add_neverd_component_library(NeverDDalvik
  AndroidFramework.cpp
  AndroidBinder.cpp
  AndroidBinderDispatch.cpp
  AndroidBinderObjects.cpp
  AndroidEventLog.cpp
  AndroidParcel.cpp
  AndroidParcelException.cpp
  AndroidServiceManager.cpp
  AndroidStatLogger.cpp
  AndroidProperties.cpp
  AndroidVersion.cpp
  Budget.cpp
  Dex.cpp
  Heap.cpp
  Library.cpp
  Model.cpp
  Runtime.cpp
  Signature.cpp
  Smali.cpp
  LLVM_COMPONENTS Support
  LINK_LIBS ZLIB::ZLIB neverd_sorted_search)
