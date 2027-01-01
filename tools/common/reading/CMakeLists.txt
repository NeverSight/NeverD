add_library(neverd_source_reading STATIC Reading.cpp StackLayout.cpp StackLifetime.cpp)
target_compile_features(neverd_source_reading PUBLIC cxx_std_20)
target_include_directories(neverd_source_reading PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../include")
