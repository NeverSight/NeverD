# Same-user discovery and deep links have no Widgets dependency.
if(NOT TARGET neverd_desktop_ipc)
  add_library(neverd_desktop_ipc STATIC
    "${CMAKE_CURRENT_LIST_DIR}/InstanceServer.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/DeepLink.cpp")
  set_target_properties(neverd_desktop_ipc PROPERTIES AUTOMOC ON)
  target_compile_features(neverd_desktop_ipc PUBLIC cxx_std_20)
  target_include_directories(neverd_desktop_ipc PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../../../include")
  target_link_libraries(neverd_desktop_ipc PUBLIC Qt6::Core Qt6::Network)
endif()
