# Shared JSON dependency for the tool transport and Qt-independent plugin host.
include_guard(GLOBAL)
include(FetchContent)
if(NOT TARGET nlohmann_json::nlohmann_json)
  set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
  # The asset API serves the same archive if the release redirect has expired.
  FetchContent_Declare(neverd_worker_json
    URL
      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
      https://api.github.com/repos/nlohmann/json/releases/assets/137901898
    HTTP_HEADER "Accept: application/octet-stream" "Cache-Control: no-cache"
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(neverd_worker_json)
endif()
