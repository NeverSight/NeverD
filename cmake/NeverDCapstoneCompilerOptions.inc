#===- NeverDCapstoneCompilerOptions.inc - Compiler option inventory -------===#
#
# NeverD Decompiler
#
#===----------------------------------------------------------------------===#

set(NEVERD_CAPSTONE_CLANG_QUALIFIERS
    "-Wno-error=incompatible-pointer-types-discards-qualifiers")

# Resolving a common PowerPC alias such as blr otherwise scans the mnemonic
# table on each decode. Select the fork's generated trie in the PPC printer
# and its lookup implementation for the arm64 slice of AppleClang Release.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    get_target_property(_capstone_archs capstone OSX_ARCHITECTURES)
    if("arm64" IN_LIST _capstone_archs OR
       (NOT _capstone_archs AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$"))
        set_property(SOURCE
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/capstone/Mapping.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/capstone/arch/PowerPC/PPCMapping.c"
            TARGET_DIRECTORY capstone APPEND PROPERTY COMPILE_OPTIONS
            "$<$<CONFIG:Release>:-Xarch_arm64;-DCAPSTONE_USE_ALIAS_TRIE>")
    endif()
    unset(_capstone_archs)
endif()
