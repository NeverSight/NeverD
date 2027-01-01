add_neverd_component_library(NeverDDecode
  Decoder.cpp
  DecoderExecutionUnit.cpp
  NativeOperands.cpp
  InstructionPattern.cpp
  InstructionRelocations.cpp

  AArch64/AArch64Decoder.cpp
  AArch64/AArch64InstructionRelocations.cpp
  AArch64/AArch64NativeOperands.cpp
  AArch64/AArch64RegisterCopy.cpp
  ARM/ARMDecoder.cpp
  ARM/ARMInstructionRelocations.cpp
  ARM/ARMNativeOperands.cpp
  AVR/AVRDecoder.cpp
  M68K/M68KDecoder.cpp
  M68K/M68KInstructionRelocations.cpp
  MIPS/MIPSDecoder.cpp
  PowerPC/PowerPCInstructionRelocations.cpp
  SPU/SPUDecoder.cpp
  X86/X86Decoder.cpp
  X86/X86MpxDecoder.cpp
  X86/X86InstructionRelocations.cpp
  X86/X86NativeOperands.cpp

  LINK_COMPONENTS
  IR
  Lift
  Support
)

# The static Capstone fork supplies the private single-instruction adapters.
target_include_directories(NeverDDecode PRIVATE
  "$<TARGET_PROPERTY:capstone_static,SOURCE_DIR>/arch/X86"
  "$<TARGET_PROPERTY:capstone_static,SOURCE_DIR>/arch/Mips")

# Resolve the ordinary x86 text fallback in the first static archive pass.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Resolve both fallback and i386 before the amd64 member brings in its helpers.
  target_link_options(NeverDDecode INTERFACE
    "LINKER:--undefined=X86_disasmIter" "LINKER:--undefined=X86_disasmIter32")
endif()

# AArch64/AArch64Decoder.cpp contains the native operand decode hot path. Keep
# it explicitly optimized in non-Debug configurations, but let Debug retain the
# toolchain's unoptimized flags for reliable stepping, local inspection, and
# MSVC runtime checks.  Use RelWithDebInfo for profiling with debug symbols.
if(MSVC)
  target_compile_options(NeverDDecode PRIVATE
    "$<$<NOT:$<CONFIG:Debug>>:/O2>")
else()
  target_compile_options(NeverDDecode PRIVATE
    "$<$<NOT:$<CONFIG:Debug>>:-O3;-fomit-frame-pointer>")
endif()
