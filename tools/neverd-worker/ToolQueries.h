//===- ToolQueries.h - Native binary tool commands -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bind the shared binary queries to a read-only worker or workbench session.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_WORKER_TOOLQUERIES_H
#define NEVERD_TOOLS_WORKER_TOOLQUERIES_H

#include "common/binary/Queries.h"

#include <memory>
#include <string>
#include <string_view>

namespace neverd::worker {
class Engine;

class ToolQueries {
  std::unique_ptr<binary_tools::Backend> Backend;
  /// The session as an agent's tools read it: files by name.
  std::unique_ptr<binary_tools::NamedFilesBackend> Files;
  std::unique_ptr<binary_tools::Queries> Queries;
  std::string ProjectId, Base;

public:
  static bool handles(std::string_view Operation);
  transport::Json execute(Engine &Session, std::string_view Operation,
                          const transport::Json &Arguments);
};
} // namespace neverd::worker

#endif // NEVERD_TOOLS_WORKER_TOOLQUERIES_H
