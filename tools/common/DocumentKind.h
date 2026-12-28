//===- DocumentKind.h - Desktop reader identities --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Stable document keys are independent of the report's display dialect.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_DOCUMENTKIND_H
#define NEVERD_TOOLS_COMMON_DOCUMENTKIND_H

#include "ScriptInput.h"

#include <string_view>

namespace neverd::script {
struct Reader {
  std::string_view Language;
  std::string_view Operation;
};

constexpr Reader reader(Kind kind) {
  switch (kind) {
  case Kind::Lua:
    return {"lua", "lua_recover"};
  case Kind::Java:
    return {"java", "jvm_recover"};
  case Kind::Python:
    return {"python", "python_recover"};
  case Kind::Wasm:
    return {"wasm", "document_wasm"};
  case Kind::Cil:
    return {"cil", "document_cil"};
  case Kind::Web:
    return {"web", "document_web"};
  case Kind::None:
    return {};
  }
  return {};
}

constexpr std::string_view languageKey(Kind kind) {
  return reader(kind).Language;
}
constexpr std::string_view operation(Kind kind) {
  return reader(kind).Operation;
}
} // namespace neverd::script

#endif // NEVERD_TOOLS_COMMON_DOCUMENTKIND_H
