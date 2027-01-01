//===- Backend.h - Where binary analysis queries run -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The engine a query runs on: one opened in this process, or the session of
/// a workbench that shares it.  Either answers as the worker protocol does,
/// with {type:"response",status,revision,project_id,payload|error}.
///
//===----------------------------------------------------------------------===//

#pragma once

#include "ResourceLimits.h"
#include "common/transport/Json.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::worker {
class Engine;
}

namespace neverd::binary_tools {
using transport::Json;

class Backend {
public:
  virtual ~Backend() = default;
  /// One operation's response; \p ExpectedRevision refuses it as stale when
  /// the project has another revision.  Throws std::runtime_error when the
  /// session itself fails.
  virtual Json query(const std::string &Operation, const Json &Payload,
                     const std::optional<std::string> &ExpectedRevision) = 0;
  /// Resolve an exact name and read its index page. On success replace the
  /// name in Payload with the resolved address for navigation checks.
  virtual Json namedIndexPage(Json &Payload,
                              const std::optional<std::string> &Revision);
  /// A bounded overview samples the current inventory without discovering it.
  virtual Json sampleFunctions(const Json &Payload,
                               const std::optional<std::string> &Revision) {
    return query("functions", Payload, Revision);
  }
  /// Tools consume only the text and header of decompilation pages.
  /// Resource reads still use query() and retain navigation tables.
  virtual Json decompileText(const Json &Payload,
                             const std::optional<std::string> &Revision) {
    return query("decompile", Payload, Revision);
  }
  /// Whether the session is a workbench's, which offers its selection and
  /// navigation.
  virtual bool attached() const = 0;
  /// Discovery only. A direct call still reports the provider's own error.
  virtual bool offers(const std::string &) const { return true; }
  /// Analysis that runs while no request waits: function discovery and the
  /// reference index, as the worker runs them between requests.  Each step
  /// is bounded, so a request waits for one step at most; a step that could
  /// not advance yet returns false.
  virtual bool hasIdleWork() const { return false; }
  virtual bool idleStep() { return false; }
};

/// An engine of this process with one input open read-only.
class EngineBackend final : public Backend {
  enum class Read { Query, TextPage, FunctionSample };
  Json execute(const std::string &Operation, const Json &Payload,
               const std::optional<std::string> &Revision, Read Kind);
  std::unique_ptr<worker::Engine> OwnedEngine;
  worker::Engine *Engine;

public:
  explicit EngineBackend(std::unique_ptr<worker::Engine> Owned);
  Json sampleFunctions(const Json &Payload,
                       const std::optional<std::string> &Revision) override {
    return execute("functions", Payload, Revision, Read::FunctionSample);
  }
  Json decompileText(const Json &Payload,
                     const std::optional<std::string> &Revision) override;
  explicit EngineBackend(worker::Engine &Session);
  ~EngineBackend() override;
  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &ExpectedRevision) override;
  bool attached() const override { return false; }
  bool offers(const std::string &Operation) const override;
  bool hasIdleWork() const override;
  bool idleStep() override;
};

/// An input the engine could not load, read as the file it is.  Its identity,
/// size and bytes by file offset answer ("metadata", "file_bytes"), and so do
/// the engine's analysis queries that read no image; every other query is
/// refused as not_loaded with the engine's reason.  The file is checked
/// against the size and time it had when this was made.
class FileBackend final : public Backend {
  std::unique_ptr<worker::Engine> OwnedEngine;
  worker::Engine *Engine;
  std::filesystem::path Path;
  std::uintmax_t Size = 0;
  std::filesystem::file_time_type Time;
  std::string Hash;
  std::string Failure;
  /// A WebAssembly module, which the engine reads as C instead of an image.
  bool Wasm = false;
  /// Its functions and data segments, once listed.
  std::optional<Json> WasmContents;
  /// The C read, as lines, and what it left out: the whole module's under
  /// "", and single functions' under separate index and name keys.
  struct WasmSource {
    std::vector<std::string> Lines;
    Json LeftOut;
  };
  std::map<std::string, WasmSource> WasmSources;
  std::vector<std::string> WasmSourceOrder;
  /// A Python bytecode input, which the engine reads code object by code
  /// object; its rendering, once read.
  bool Python = false;
  struct PythonCode {
    struct Function {
      std::string Id, Name, Status;
      Json FirstLine;
      std::size_t Instructions = 0, Begin = 0, End = 0;
    };
    std::vector<std::string> Lines;
    std::vector<Function> Functions;
    std::string Status;
    Json Diagnostics;
  };
  std::optional<PythonCode> PythonRead;

  const Json &wasmContents();
  const WasmSource &wasmSource(const std::string &Function,
                               std::optional<uint32_t> Index, bool InferFields);
  Json wasmSourcePage(const Json &Payload);
  Json wasmModulePage(const Json &Payload);
  const PythonCode &pythonCode();
  Json pythonCodePage(const Json &Payload);
  Json pythonListPage(const Json &Payload);
  /// The tools that read this file instead of an image.
  std::vector<std::string> readers() const;

public:
  /// \p Refusal is the engine's reason; a missing or unreadable file throws
  /// it back as load_failed.  \p Session answers the queries that read no
  /// image.
  FileBackend(worker::Engine &Session, const std::filesystem::path &Input,
              const std::string &Refusal);
  FileBackend(std::unique_ptr<worker::Engine> Owned,
              const std::filesystem::path &Input, const std::string &Refusal);
  ~FileBackend() override;
  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &ExpectedRevision) override;
  bool attached() const override { return false; }
  bool offers(const std::string &Operation) const override;
};

/// \p Input opened read-only in \p Session, or a FileBackend when the engine
/// refuses the file's contents (load_failed).  Other failures throw.
std::unique_ptr<Backend> openInput(worker::Engine &Session,
                                   const std::string &Input);
/// The same in an engine of this process; every failure throws a
/// std::runtime_error that says the input could not be opened.
std::unique_ptr<Backend> openInput(const std::filesystem::path &Input);

/// A workbench session the user shared, reached through the credentials it
/// wrote: a local socket, or a named pipe on Windows, and a token.
class AttachBackend final : public Backend {
  struct Channel;
  std::unique_ptr<Channel> Session;
  std::uint64_t Serial = 0;
  Json OptionalReads;

  Json next();

public:
  explicit AttachBackend(
      const std::filesystem::path &Credentials,
      std::chrono::seconds Timeout = std::chrono::seconds(
          ::neverd::limits::binary_tools::kBackendAttachBackendSeconds));
  ~AttachBackend() override;
  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &ExpectedRevision) override;
  bool attached() const override { return true; }
  bool offers(const std::string &Operation) const override;
};

/// A session whose answers name the input and the files read with it by
/// file name, and leave out where the host keeps them.  The answers are for
/// a reader that was not given the host's file system: the metadata and the
/// headers say which file, not in which directory.  What the image itself
/// records, such as the PDB path its debug directory names, is unchanged.
class NamedFilesBackend final : public Backend {
  Backend &Inner;
  bool Naming;

public:
  explicit NamedFilesBackend(Backend &Inner, bool Naming = true)
      : Inner(Inner), Naming(Naming) {}
  /// Whether answers name files; a session may learn it once its reader
  /// has said so.
  void setNaming(bool On) { Naming = On; }
  Json namedIndexPage(Json &Payload,
                      const std::optional<std::string> &Revision) override {
    return Inner.namedIndexPage(Payload, Revision);
  }
  Json sampleFunctions(const Json &Payload,
                       const std::optional<std::string> &Revision) override {
    return Inner.sampleFunctions(Payload, Revision);
  }
  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &ExpectedRevision) override;
  Json decompileText(const Json &Payload,
                     const std::optional<std::string> &Revision) override {
    return Inner.decompileText(Payload, Revision);
  }
  bool attached() const override { return Inner.attached(); }
  bool offers(const std::string &Operation) const override {
    return Inner.offers(Operation);
  }
  bool hasIdleWork() const override { return Inner.hasIdleWork(); }
  bool idleStep() override { return Inner.idleStep(); }
};

/// Worker framing: a 4-byte big-endian length, then that many bytes of a
/// JSON object, at most 8 MiB.
std::string encodeFrame(const Json &Message);
/// The size a frame header announces; throws for zero or more than 8 MiB.
std::uint32_t frameLength(const unsigned char Header[4]);

} // namespace neverd::binary_tools
