//===- UniqueJson.h - Reject duplicate JSON keys ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_UNIQUEJSON_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_UNIQUEJSON_H

#include <QByteArray>
#include <QList>
#include <QStringView>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>

namespace neverd::harness {
/// Neither an output declaration nor a file lookup can rely on the last
/// of several values for the same key. Throws on malformed or duplicate input.
inline nlohmann::json parseUniqueJson(QStringView text) {
  QList<std::set<std::string>> objects;
  const auto bytes = text.toUtf8();
  return nlohmann::json::parse(
      bytes.begin(), bytes.end(),
      [&](int, nlohmann::json::parse_event_t event, nlohmann::json &value) {
        if (event == nlohmann::json::parse_event_t::object_start)
          objects.emplaceBack();
        else if (event == nlohmann::json::parse_event_t::object_end)
          objects.removeLast();
        else if (event == nlohmann::json::parse_event_t::key) {
          const auto &key = value.get_ref<const std::string &>();
          if (!objects.last().insert(key).second)
            throw std::invalid_argument("duplicate key");
        }
        return true;
      });
}
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_UNIQUEJSON_H
