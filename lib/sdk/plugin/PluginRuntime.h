//===- PluginRuntime.h - Unified plugin runtime adapter ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_PLUGIN_PLUGINRUNTIME_H
#define NEVERD_SDK_PLUGIN_PLUGINRUNTIME_H

#include "neverd/sdk/NeverDPlugin.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

/// An immutable file mapping owned by one SDK session, not by the registry.
/// A listing needs only boundary and spelling. Lifting additionally requests
/// a bytecode encoding for validation by the shared decoder.
struct ProcessorMapping {
  struct Instruction {
    unsigned Size = 0;
    std::string Text;
    std::string Unsupported;
    std::string Encoding;
  };
  std::string Code;
  std::string Description;
  virtual ~ProcessorMapping() = default;
  virtual bool decode(std::string_view Bytes, uint64_t PC, bool Lift,
                      Instruction &Out, std::string &Error) = 0;
  virtual std::string request(uint64_t Entry, const char *Output,
                              std::string &Error) = 0;
};

/// Private lifecycle adapter shared by native and Python plugin hosts.
class PluginRuntime {
public:
  virtual ~PluginRuntime() = default;

  virtual const neverd_plugin_t &descriptor() const = 0;
  virtual const char *kind() const = 0;

  virtual int init(neverd_session_t Session) = 0;
  virtual void term() = 0;
  virtual int run(neverd_session_t Session, int Arg) = 0;
  virtual int event(const neverd_event_t &Event) = 0;

  /// Synchronous external architecture query. Empty means unsupported or
  /// failed; the native descriptor's legacy Run ABI is unchanged.
  virtual std::string architecture(std::string_view, std::string_view) {
    return {};
  }
  virtual std::unique_ptr<ProcessorMapping> openProcessor(std::string_view,
                                                          std::string_view) {
    return {};
  }

  /// Return the last language/runtime diagnostic, if one exists.
  virtual std::string lastError() const = 0;
};

#endif // NEVERD_SDK_PLUGIN_PLUGINRUNTIME_H
