if(NOT TARGET neverd_tool_json)
  add_subdirectory(../transport transport)
endif()
if(NOT TARGET neverd_source_reading)
  add_subdirectory(../reading reading)
endif()
find_package(Threads REQUIRED)

add_library(neverd_binary_queries STATIC AnalysisQueries.cpp ARMModes.cpp Backend.cpp FileCache.cpp Queries.cpp Tools.cpp)
target_compile_features(neverd_binary_queries PUBLIC cxx_std_20)
target_include_directories(neverd_binary_queries PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/../.."
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../include")
target_link_libraries(neverd_binary_queries PUBLIC neverd_tool_json neverd_source_reading Threads::Threads)
