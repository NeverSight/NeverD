include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDPerformance.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDZlib.cmake")
neverd_add_sorted_search()

# The binary-file ISA model (scripts/generate_isa_model.py), embedded so a
# lookup reads no file at run time.
set(NEVERD_ISA_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/Raw/ISAModel.bin")
set(NEVERD_ISA_MODEL_INC "${CMAKE_CURRENT_BINARY_DIR}/Raw/ISAModel.inc")
add_custom_command(
  OUTPUT "${NEVERD_ISA_MODEL_INC}"
  COMMAND "${CMAKE_COMMAND}" "-DINPUT=${NEVERD_ISA_MODEL}"
          "-DOUTPUT=${NEVERD_ISA_MODEL_INC}"
          -P "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
  DEPENDS "${NEVERD_ISA_MODEL}" "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
  COMMENT "Embedding the binary-file ISA model"
  VERBATIM)

set(NEVERD_WINDOWS_ORDINALS "${CMAKE_CURRENT_BINARY_DIR}/COFF/WindowsOrdinalImports.inc")
add_custom_command(
  OUTPUT "${NEVERD_WINDOWS_ORDINALS}"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/microsoft_ordinal_imports.py"
          "${NEVERD_WINDOWS_ORDINALS}"
  DEPENDS "${PROJECT_SOURCE_DIR}/scripts/microsoft_ordinal_imports.py"
          "${PROJECT_SOURCE_DIR}/scripts/MicrosoftOrdinalSDKInputs.json"
  COMMENT "Generating Windows SDK ordinal import names"
  VERBATIM)

set(NEVERD_OBJC_RECEIVERS "${CMAKE_CURRENT_BINARY_DIR}/ObjC/PackedReceiverDeclarations.inc")
set(_neverd_receiver_inputs
  "${CMAKE_CURRENT_SOURCE_DIR}/ObjC/ObjCIOSReceiverDeclarations.inc"
  "${CMAKE_CURRENT_SOURCE_DIR}/ObjC/ObjCReceiverDeclarations.inc")
add_custom_command(
  OUTPUT "${NEVERD_OBJC_RECEIVERS}"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/pack_objc_receiver_declarations.py"
          "${NEVERD_OBJC_RECEIVERS}" ${_neverd_receiver_inputs}
  DEPENDS "${PROJECT_SOURCE_DIR}/scripts/pack_objc_receiver_declarations.py" ${_neverd_receiver_inputs}
  COMMENT "Packing Objective-C receiver declarations"
  VERBATIM)
set_property(SOURCE ObjC/ObjCReceiverDeclarations.cpp APPEND PROPERTY
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/ObjC")

set(NEVERD_ANDROID12_GKI_ABI "" CACHE FILEPATH
  "Optional Android 12 arm64 common/android/abi_gki_aarch64.xml module interface")
if(NEVERD_ANDROID12_GKI_ABI)
  set(_neverd_gki_abi "${CMAKE_CURRENT_BINARY_DIR}/GKI/AArch64GKI.inc")
  add_custom_command(
    OUTPUT "${_neverd_gki_abi}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/pack_android_gki_abi.py"
            "${NEVERD_ANDROID12_GKI_ABI}" "${_neverd_gki_abi}"
    DEPENDS "${PROJECT_SOURCE_DIR}/scripts/pack_android_gki_abi.py" "${NEVERD_ANDROID12_GKI_ABI}"
    COMMENT "Packing Android 12 arm64 module declarations"
    VERBATIM)
  set_property(SOURCE AArch64LinuxFunctions.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/GKI")
  set_property(SOURCE AArch64LinuxFunctions.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_ANDROID12_GKI_ABI)
endif()

set(NEVERD_ANDROID12_GKI_BUILD "" CACHE PATH
  "Optional Android 12 arm64 GKI output tree with kernel.release, .config and matching sources")
if(NEVERD_ANDROID12_GKI_BUILD)
  file(GLOB_RECURSE _neverd_gki_sources CONFIGURE_DEPENDS
       "${NEVERD_ANDROID12_GKI_BUILD}/source/include/*.h"
       "${NEVERD_ANDROID12_GKI_BUILD}/source/arch/arm64/include/*.h")
  file(GLOB _neverd_gki_versions CONFIGURE_DEPENDS
       "${NEVERD_ANDROID12_GKI_BUILD}/Module.symvers"
       "${NEVERD_ANDROID12_GKI_BUILD}/kernel/config_data.gz")
  if(EXISTS "${NEVERD_ANDROID12_GKI_BUILD}/kernel/config_data.gz")
    file(GLOB _libfdt_headers CONFIGURE_DEPENDS
         "${NEVERD_ANDROID12_GKI_BUILD}/source/scripts/dtc/libfdt/libfdt.h"
         "${NEVERD_ANDROID12_GKI_BUILD}/source/scripts/dtc/libfdt/libfdt_internal.h")
    list(APPEND _neverd_gki_sources ${_libfdt_headers})
    # Select headers next to Kbuild components, and C files only for
    # corresponding objects. Do not read the saved compiler commands.
    set(_neverd_gki_components)
    foreach(_component IN ITEMS arch/arm64 block certs crypto drivers fs init io_uring ipc kernel lib mm net security sound usr virt)
      file(GLOB_RECURSE _rules CONFIGURE_DEPENDS RELATIVE "${NEVERD_ANDROID12_GKI_BUILD}"
           "${NEVERD_ANDROID12_GKI_BUILD}/${_component}/.built-in.a.cmd"
           "${NEVERD_ANDROID12_GKI_BUILD}/${_component}/.*.o.cmd")
      foreach(_rule IN LISTS _rules)
        if(NOT IS_SYMLINK "${NEVERD_ANDROID12_GKI_BUILD}/${_rule}")
          get_filename_component(_dir "${_rule}" DIRECTORY)
          list(APPEND _neverd_gki_components "${_dir}")
        endif()
      endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _neverd_gki_components)
    foreach(_dir IN LISTS _neverd_gki_components)
      file(GLOB _local_headers CONFIGURE_DEPENDS
           "${NEVERD_ANDROID12_GKI_BUILD}/source/${_dir}/*.h")
      list(APPEND _neverd_gki_sources ${_local_headers})
      file(GLOB _local_sources CONFIGURE_DEPENDS
           "${NEVERD_ANDROID12_GKI_BUILD}/source/${_dir}/*.c")
      foreach(_source IN LISTS _local_sources)
        get_filename_component(_stem "${_source}" NAME_WLE)
        set(_object "${NEVERD_ANDROID12_GKI_BUILD}/${_dir}/.${_stem}.o.cmd")
        if(EXISTS "${_object}" AND NOT IS_SYMLINK "${_object}" AND
           NOT IS_DIRECTORY "${_object}" AND NOT IS_SYMLINK "${_source}")
          list(APPEND _neverd_gki_sources "${_source}")
        endif()
      endforeach()
    endforeach()
  endif()
  # Invalidate the packed output on removals or additions of older files.
  set(_neverd_gki_inputs "${CMAKE_CURRENT_BINARY_DIR}/GKI/inputs.txt")
  file(GENERATE OUTPUT "${_neverd_gki_inputs}"
       CONTENT "${_neverd_gki_sources};${_neverd_gki_versions}\n")
  set(_neverd_gki_headers "${CMAKE_CURRENT_BINARY_DIR}/GKI/AArch64GKIHeaders.inc")
  set(_neverd_gki_packer "${PROJECT_SOURCE_DIR}/scripts/pack_android_gki_headers.py")
  add_custom_command(
    OUTPUT "${_neverd_gki_headers}"
    COMMAND "${Python3_EXECUTABLE}" "${_neverd_gki_packer}"
            "${NEVERD_ANDROID12_GKI_BUILD}" "${_neverd_gki_headers}"
    DEPENDS "${_neverd_gki_packer}" "${_neverd_gki_inputs}"
            ${_neverd_gki_sources} ${_neverd_gki_versions}
            "${NEVERD_ANDROID12_GKI_BUILD}/include/config/kernel.release"
            "${NEVERD_ANDROID12_GKI_BUILD}/.config"
    COMMENT "Packing Android 12 arm64 public declarations and tracepoints"
    VERBATIM)
  set_property(SOURCE AArch64LinuxFunctions.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/GKI")
  set_property(SOURCE AArch64LinuxFunctions.cpp AArch64LinuxKernel.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_ANDROID12_GKI_BUILD)
endif()

# Keep the target-specific Highway compilation local to the two kernel
# word searches. The loader also uses the scalar implementation on its own.
add_library(neverd_arm64_linux_scan OBJECT AArch64LinuxBranchScan.cpp)
target_compile_features(neverd_arm64_linux_scan PRIVATE cxx_std_20)
target_include_directories(neverd_arm64_linux_scan PRIVATE
  "${CMAKE_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(neverd_arm64_linux_scan SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
set_target_properties(neverd_arm64_linux_scan PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NEVERD_ENABLE_HIGHWAY)
  target_link_libraries(neverd_arm64_linux_scan PRIVATE hwy)
  target_compile_definitions(neverd_arm64_linux_scan PRIVATE NEVERD_USE_HIGHWAY=1)
endif()

# The fixed frame Windows x64 unwind codes record, which the lift's frame
# proof and the output gate both read; it needs nothing of the loader.
add_neverd_component_library(NeverDX64UnwindFrame
  COFF/eh/X64UnwindFrame.cpp
)

add_neverd_component_library(NeverDLoader
  Apple/Img4.cpp
  LinuxKallsyms.cpp
  AArch64LinuxFunctions.cpp
  AArch64LinuxKallsyms.cpp
  AArch64LinuxEL1Vectors.cpp
  AArch64LinuxExceptions.cpp
  AArch64LinuxEntry.cpp
  AArch64LinuxEFI.cpp
  AArch64LinuxEFICallbacks.cpp
  AArch64LinuxFrames.cpp
  AArch64LinuxDebugSwitch.cpp
  AArch64LinuxGuest.cpp
  AArch64LinuxHypInit.cpp
  ${_neverd_gki_abi}
  ${_neverd_gki_headers}
  AArch64LinuxKernel.cpp
  AArch64LinuxPGD.cpp
  AArch64LinuxTrace.cpp
  AArch64LinuxVectors.cpp
  LinuxBoot.cpp
  LinuxBootCompression.cpp
  LinuxBootEFI.cpp
  LinuxKernelBuild.cpp
  LinuxKernelConfig.cpp
  LinuxKernelTypes.cpp
  X86LinuxPatchSites.cpp
  AArch64/PrologueStack.cpp
  FrameRegisters.cpp
  ItaniumVTable.cpp
  Cxx/CxxClasses.cpp
  Cxx/ItaniumRTTI.cpp
  Cxx/MicrosoftRTTI.cpp
  IDA/IDADatabase.cpp
  CIL/CILCode.cpp
  CIL/CILMetadata.cpp
  CIL/CILNames.cpp
  CIL/CILReferences.cpp
  CIL/CILSignature.cpp
  NE/NECode.cpp
  NE/NEModule.cpp
  ISO/ISO9660.cpp
  PSX/PSXDisc.cpp
  PSX/PSXExecutable.cpp
  PSX/PSXLoader.cpp
  RPX/RPXLoader.cpp
  RPX/RPXModule.cpp
  Vita/VitaLoader.cpp
  Vita/VitaModule.cpp
  Vita/VitaNames.cpp
  Archive/StaticLibrary.cpp
  Archive/StaticLibraryLoader.cpp
  ESP/ESPAppImage.cpp
  ESP/ESPImageLoader.cpp
  XBE/XBELoader.cpp
  XBE/XBEModule.cpp
  XBE/XboxDisc.cpp
  Wasm/WasmCode.cpp
  Wasm/WasmModule.cpp
  COFF/COFFLoader.cpp
  COFF/ControlFlowEntries.cpp
  COFF/COFFLoaderUtils.cpp
  COFF/COFFObjectExterns.cpp
  COFF/COFFObjectView.cpp
  COFF/PEHybrid.cpp
  COFF/PEImports.cpp
  COFF/PEHeaderMapping.cpp
  COFF/PEHeaderInitialization.cpp
  COFF/PEFixedImage.cpp
  COFF/PEProgramExports.cpp
  COFF/RichHeader.cpp
  COFF/RTTI.cpp
  COFF/ARM64CxxCatch.cpp
  COFF/ARMFH3Frame.cpp
  COFF/MsvcCxxStates.cpp
  COFF/eh/COFFDelphiEH.cpp
  COFF/eh/COFFException.cpp
  COFF/eh/COFFExceptionCommon.cpp
  COFF/eh/COFFExceptionFH3.cpp
  COFF/eh/COFFExceptionFH4.cpp
  COFF/eh/COFFExceptionGS.cpp
  COFF/eh/COFFExceptionPersonality.cpp
  COFF/eh/COFFExceptionSEH.cpp
  COFF/eh/COFFExceptionX64.cpp
  COFF/eh/COFFRegistrationEH.cpp
  COFF/eh/COFFRegistrationEHRange.cpp
  COFF/eh/COFFRegistrationEHCallback.cpp
  COFF/eh/COFFRegistrationEHCallbackRange.cpp
  COFF/eh/COFFRegistrationEHBodyRange.cpp
  COFF/eh/COFFRegistrationEHCallBoundary.cpp
  COFF/eh/COFFRegistrationEHRealignment.cpp
  COFF/eh/COFFRegistrationEHFixedFrame.cpp
  COFF/eh/COFFRegistrationEHEncoding.cpp
  COFF/eh/COFFRegistrationEHCommon.cpp
  COFF/eh/COFFRegistrationEHPointers.cpp
  COFF/eh/COFFRegistrationEHFuncInfo.cpp
  COFF/eh/COFFRegistrationEHHandler.cpp
  COFF/eh/COFFRegistrationEH4Wrapper.cpp
  COFF/eh/COFFRegistrationScalarLeaf.cpp
  COFF/eh/COFFRegistrationEHPersonality.cpp
  COFF/eh/COFFRegistrationEHScan.cpp
  COFF/eh/COFFRegistrationEHCxxHelper.cpp
  COFF/eh/COFFSEH4Entry.cpp
  COFF/eh/COFFStackProbe.cpp
  COFF/eh/COFFCxxEpilogue.cpp
  COFF/eh/COFFRegistrationEHAlignedEntry.cpp
  COFF/eh/COFFRegistrationEHScopeTable.cpp
  COFF/eh/COFFRegistrationEHThrowInfo.cpp
  COFF/eh/SEHGuardedRange.cpp
  COFF/unwind/COFFUnwind.cpp
  COFF/unwind/COFFUnwindARM32Codes.cpp
  COFF/unwind/COFFUnwindARM64Codes.cpp
  COFF/unwind/COFFUnwindARMCommon.cpp
  COFF/unwind/COFFUnwindARMPacked.cpp
  DWARF/AArch64ReturnAddressState.cpp
  ReturnAddressSigning.cpp
  DWARF/ColdFragments.cpp
  DWARF/EHFrame.cpp
  DWARF/EHFrameCFI.cpp
  DWARF/EHFrameEncoding.cpp
  DWARF/ItaniumEH.cpp
  DWARF/LSDA.cpp
  CodePointerSources.cpp
  ConstantCodeSlots.cpp
  DataSymbolBinding.cpp
  DirectBranch.cpp
  ELF/ARMEHABI.cpp
  ELF/ARMEHABIEntry.cpp
  ELF/ARMEHABIIndex.cpp
  ELF/ARMEHABITypeTable.cpp
  ELF/ARMEHABIUnwind.cpp
  ELF/ELFDynamicSections.cpp
  ELF/ELFGNUProperty.cpp
  ELF/ELFLoader.cpp
  ELF/ELFARMProfile.cpp
  ELF/ELFAVRProfile.cpp
  ELF/ELFIntegerProfile.cpp
  ELF/ELFRISCVLinkage.cpp
  ELF/ELFPPC64Descriptors.cpp
  ELF/ELFPPC32Linkage.cpp
  ELF/ELFSPARCLinkage.cpp
  ELF/ELFXtensaProfile.cpp
  ELF/ELFPPC64Entries.cpp
  ELF/ELFPPC64Linkage.cpp
  ELF/ELFMIPSProfile.cpp
  ELF/ELFMIPSInstructionRelocations.cpp
  ELF/ELFMIPSDynamic.cpp
  ELF/ELFMIPSProcedures.cpp
  ELF/EmbeddedELF.cpp
  ELF/ELFLoaderExterns.cpp
  ELF/ELFLoaderRelocations.cpp
  ELF/ELFLoaderSections.cpp
  ELF/ELFLoaderSegments.cpp
  ELF/ELFLoaderUtils.cpp
  ELF/ELFProgramMetadata.cpp
  ELF/ELFProgramLinking.cpp
  ELF/LinuxKernelExports.cpp
  ELF/LinuxModuleImports.cpp
  ELF/LinuxModuleVersions.cpp
  ELF/X86KernelSymbols.cpp
  ELF/SBFELFLoader.cpp
  EVM/EVMLoader.cpp
  Raw/CortexM.cpp
  Raw/GameBoyAdvance.cpp
  Raw/ISAIdentify.cpp
  Raw/M68KVectorTable.cpp
  Raw/MegaDrive.cpp
  Raw/RawFingerprints.cpp
  Raw/RawLoader.cpp
  ${NEVERD_ISA_MODEL_INC}
  ${NEVERD_WINDOWS_ORDINALS}
  ExecutableCodeOwnerIndex.cpp
  ImageProfile.cpp
  ExceptionEdge.cpp
  FunctionNames.cpp
  Go/GoDeferInfo.cpp
  Go/GoFuncTable.cpp
  Go/GoInterfaceMethods.cpp
  Go/GoModuleData.cpp
  Go/GoPclntab.cpp
  Go/GoRuntimeEH.cpp
  Go/GoStackMaps.cpp
  LinkerThunk.cpp
  Loader.cpp
  ObjectExterns.cpp
  PointerRelocation.cpp
  StaticSymbolTable.cpp
  MachO/DarwinRuntimeCalls.cpp
  MachO/DarwinThreadLocal.cpp
  MachO/DyldSharedCache.cpp
  MachO/DyldCacheImage.cpp
  MachO/DyldCacheLoading.cpp
  MachO/DarwinSourceDeclarations.cpp
  MachO/CFunctionParameterCalls.cpp
  MachO/ImmutableNativeCalls.cpp
  MachO/DataInCode.cpp
  MachO/FunctionBody.cpp
  MachO/ImmutableNativeFrame.cpp
  MachO/RuntimeFunctionAddress.cpp
  MachO/MachOArm64eFixups.cpp
  MachO/MachOChainedFixups.cpp
  MachO/MachOFileset.cpp
  MachO/MachOARM32Mode.cpp
  MachO/MachOCompactUnwind.cpp
  MachO/MachOCompactUnwindEncoding.cpp
  MachO/MachODyldBind.cpp
  MachO/MachOThreadedBind.cpp
  MachO/MachODyldRebase.cpp
  MachO/MachOProgramLinking.cpp
  MachO/MachOExceptions.cpp
  MachO/MachOI386Relocations.cpp
  MachO/MachOIndirectSymbols.cpp
  MachO/MachOLoader.cpp
  MachO/MachOExecutionImage.cpp
  MachO/MachOLoaderUtils.cpp
  MachO/MachOMetadataPointer.cpp
  MachO/MachOLocalFunction.cpp
  MachO/MachOObjectExterns.cpp
  MachO/SourceRegisterCopy.cpp
  MachO/SourceLocalCall.cpp
  ObjC/ObjCClassGetterCalls.cpp
  ObjC/ObjCContextCallEffects.cpp
  MachO/MachORelocations.cpp
  ObjC/ObjCEH.cpp
  ObjC/ObjCMethods.cpp
  ObjC/ObjCMethodLists.cpp
  ObjC/ObjCRelativeLists.cpp
  ObjC/ObjCProtocols.cpp
  ObjC/ObjCProperties.cpp
  ObjC/ObjCReceiverDeclarations.cpp
  "${NEVERD_OBJC_RECEIVERS}"
  ObjC/ObjCMetadataJSON.cpp
  ObjC/ObjCStorage.cpp
  ObjC/ObjCConstantStrings.cpp
  ObjC/ObjCConstantObjects.cpp
  ReadOnlyBytes.cpp
  ObjC/ObjCEncoding.cpp
  ObjC/ObjCBlocks.cpp
  ObjC/ObjCBlockCallHints.cpp
  ObjC/ObjCCallHints.cpp
  ObjC/ObjCSourceDeclarations.cpp
  ObjC/ObjCFormattedCalls.cpp
  ObjC/ObjCSentinelCalls.cpp
  Swift/SwiftMetadata.cpp
  Swift/SwiftMangledValueConstructorABI.cpp
  Swift/SwiftABI.cpp
  Swift/SwiftRuntimeSource.cpp
  Swift/SwiftRuntimeCalls.cpp
  Swift/SwiftConsumedInputEffects.cpp
  Swift/SwiftOpaqueValueEffects.cpp
  Swift/SwiftAccessEffects.cpp
  Swift/SwiftValueBufferEffects.cpp
  Swift/SwiftStringCalls.cpp
  Swift/SwiftValueWitnessCalls.cpp
  Swift/SwiftVirtualCalls.cpp
  Rust/RustEH.cpp
  discovery/FunctionDiscovery.cpp
  discovery/AArch64/FunctionDiscoveryAArch64.cpp
  discovery/ARM/FunctionDiscoveryARM.cpp
  discovery/ARM/LiteralPoolARM.cpp
  discovery/ARM/RelocatedCodeARM.cpp
  discovery/X86/FunctionDiscoveryX86.cpp
  discovery/MIPS/FunctionDiscoveryMIPS.cpp
  language/LanguageEH.cpp
  language/LanguagePersonality.cpp
  language/LanguageRuntime.cpp
  language/StringLiteralSymbols.cpp
  language/SymbolSpelling.cpp
  language/SymbolSpellingCxx.cpp
  language/SymbolSpellingD.cpp
  language/SymbolSpellingObjC.cpp
  language/SymbolSpellingRust.cpp
  language/SymbolSpellingSwift.cpp

  LINK_COMPONENTS
  Compression
  Digest
  EVM
  IR
  SBF
  Support
  Types
  X64UnwindFrame

  LINK_LIBS
  LLVMSwiftDemangle
  ZLIB::ZLIB
  neverd_arm64_linux_scan
  neverd_sorted_search
  neverd_text_acceleration
)

target_include_directories(NeverDLoader PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/Raw")
target_include_directories(NeverDLoader PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/COFF")

# Stream standalone frames with the same static SDK as debug and web readers.
# LLVM can still decode sized x86 payloads in builds without this SDK.
find_package(zstd 1.5.7 EXACT CONFIG QUIET)
if(zstd_FOUND AND TARGET zstd::libzstd_static)
  target_link_libraries(NeverDLoader PRIVATE zstd::libzstd_static)
  set_property(SOURCE LinuxBootCompression.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_BOOT_ZSTD=1)
endif()

# Let the CLI's static entry check see each archive's actual location.
# Only promote imports defined here, leaving any parent targets alone.
function(neverd_link_kernel_codec target feature)
  get_property(_imports DIRECTORY PROPERTY IMPORTED_TARGETS)
  if(target IN_LIST _imports)
    set_property(TARGET ${target} PROPERTY IMPORTED_GLOBAL TRUE)
  endif()
  target_link_libraries(NeverDLoader PRIVATE ${target})
  set_property(SOURCE LinuxBootCompression.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_BOOT_${feature}=1)
endfunction()

# Keep optional stream decoders out of the runtime dependency list.
function(neverd_linux_kernel_codecs)
  set(CMAKE_FIND_LIBRARY_SUFFIXES "${CMAKE_STATIC_LIBRARY_SUFFIX}")
  find_package(LibLZMA QUIET)
  if(LibLZMA_FOUND AND TARGET LibLZMA::LibLZMA)
    neverd_link_kernel_codec(LibLZMA::LibLZMA XZ)
  endif()

  # Some distributions provide a static bzip2 archive that the ELF
  # linker cannot include in libneverd. Check the actual decoder.
  find_package(BZip2 QUIET)
  if(NOT TARGET BZip2::BZip2)
    return()
  endif()
  if(UNIX AND NOT APPLE)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS -fPIC)
    set(CMAKE_REQUIRED_LINK_OPTIONS -shared)
    set(CMAKE_REQUIRED_LIBRARIES BZip2::BZip2)
    check_cxx_source_compiles([=[
      #include <bzlib.h>
      int decode(bz_stream *Stream) { return BZ2_bzDecompress(Stream); }
    ]=] NEVERD_BZIP2_IN_SHARED_LIBRARY)
    if(NOT NEVERD_BZIP2_IN_SHARED_LIBRARY)
      message(STATUS "Linux boot bzip2 disabled: archive cannot link into a shared library")
      return()
    endif()
  endif()
  neverd_link_kernel_codec(BZip2::BZip2 BZIP2)
endfunction()
neverd_linux_kernel_codecs()
