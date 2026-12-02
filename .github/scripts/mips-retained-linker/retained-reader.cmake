# Standalone LLD imports the native LLVM SDK during its top-level configure.
function(select_retained_reader)
  if(NOT LLD_BUILT_STANDALONE OR NOT TARGET LLVMObject)
    message(FATAL_ERROR "The retained symbol reader requires a standalone LLD SDK build")
  endif()
  if(NOT IS_ABSOLUTE "${NEVERD_RETAINED_LLVM_OBJECT}" OR
     NOT EXISTS "${NEVERD_RETAINED_LLVM_OBJECT}")
    message(FATAL_ERROR "Supply the absolute path to LLVMObject from the bitcode producer's SDK")
  endif()
  set_target_properties(LLVMObject PROPERTIES
    IMPORTED_LOCATION_RELEASE "${NEVERD_RETAINED_LLVM_OBJECT}")
  set(locations "")
  foreach(component LLVMObject LLVMBinaryFormat LLVMCore LLVMBitReader LLVMBitstreamReader LLVMLTO
                    LLVMMipsCodeGen LLVMMipsDesc LLVMMipsInfo)
    string(APPEND locations "${component}=$<TARGET_FILE:${component}>\n")
  endforeach()
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/retained-reader-libraries.txt"
       CONTENT "${locations}")
endfunction()

cmake_language(DEFER CALL select_retained_reader)
