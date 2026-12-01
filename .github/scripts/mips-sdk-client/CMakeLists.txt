cmake_minimum_required(VERSION 3.24)
project(MipsSDKConsumer LANGUAGES C CXX)
find_package(LLVM REQUIRED CONFIG)
add_executable(package-consumer consumer.cpp)
target_compile_features(package-consumer PRIVATE cxx_std_17)
target_include_directories(package-consumer SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(package-consumer PRIVATE LLVMIRReader LLVMCore LLVMTarget
  LLVMMipsAsmParser LLVMMipsCodeGen LLVMMipsDisassembler LLVMMipsDesc LLVMMipsInfo)
