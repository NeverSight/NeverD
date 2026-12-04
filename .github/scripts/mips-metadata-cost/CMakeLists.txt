cmake_minimum_required(VERSION 3.25)
project(MipsMetadataCost LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG)
add_executable(metadata-read-cost measure.cpp "${NEVERD_READER_SOURCE}")
target_compile_features(metadata-read-cost PRIVATE cxx_std_20)
target_include_directories(metadata-read-cost SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
add_definitions(${LLVM_DEFINITIONS})
target_link_libraries(metadata-read-cost PRIVATE LLVMLTO LLVMObject LLVMMC LLVMBitWriter)
