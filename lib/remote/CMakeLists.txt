# A client of the GDB remote serial protocol, for the debug command.
add_neverd_component_library(NeverDRemoteDebug
  GdbRemote.cpp
  LLVM_COMPONENTS Support
)
if(WIN32)
  target_link_libraries(NeverDRemoteDebug PRIVATE ws2_32)
endif()
