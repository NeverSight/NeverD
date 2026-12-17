//===- InputBytes.cpp - Byte ranges of an opened input file ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read a range of the original input file by file offset.
///
//===----------------------------------------------------------------------===//

#include "InputBytes.h"

#include <algorithm>
#include <fstream>
#include <system_error>
#include <vector>

namespace neverd::worker {
namespace fs = std::filesystem;

Json readInputBytes(const fs::path &path, std::uintmax_t openedSize,
                    fs::file_time_type openedTime, const Json &payload) {
  const auto offset = parseAddress(stringField(payload, "file_offset"));
  const auto size = sizeField(
      payload, "size",
      ::neverd::limits::worker::kEngineExecuteImplBytesSizeSizeSizeFieldDefault,
      ::neverd::limits::worker::kEngineExecuteImplBytesSizeSizeSizeFieldMax);
  if (!size || offset > openedSize)
    throw Error(
        "invalid_request",
        "Size must be positive and the file offset must be within the input");
  const auto checkInput = [&] {
    std::error_code ec;
    if (fs::file_size(path, ec) != openedSize || ec ||
        fs::last_write_time(path, ec) != openedTime || ec)
      throw Error("input_changed", "The original input changed; reopen it");
  };
  checkInput();
  std::ifstream input(path, std::ios::binary);
  const auto count = std::min<std::uintmax_t>(size, openedSize - offset);
  std::vector<unsigned char> buffer(count);
  if (!input.seekg(static_cast<std::streamoff>(offset)) ||
      (count && !input.read(reinterpret_cast<char *>(buffer.data()),
                            static_cast<std::streamsize>(count))))
    throw Error("read_failed", "Cannot read the requested original-file range");
  checkInput();
  const auto end = offset + count;
  return {{"file_offset", hexAddress(offset)},
          {"file_size", hexAddress(openedSize)},
          {"requested_size", size},
          {"bytes_read", count},
          {"encoding", "hex"},
          {"data", hexBytes(buffer.data(), buffer.size())},
          {"eof", end == openedSize},
          {"next_file_offset",
           end < openedSize ? Json(hexAddress(end)) : Json(nullptr)}};
}

} // namespace neverd::worker
