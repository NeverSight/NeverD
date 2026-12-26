//===- PointerCallText.h - Calls through pointers in C text -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TEST_POINTERCALLTEXT_H
#define NEVERD_TEST_POINTERCALLTEXT_H

#include <cstddef>
#include <string>

namespace pointer_call_text_test {

/// The place behind the parenthesis that closes the one \p Body opens at
/// \p Open.
inline size_t behindParenthesis(const std::string &Body, size_t Open) {
  int Depth = 0;
  do
    Depth += (Body[Open] == '(') - (Body[Open] == ')');
  while (++Open < Body.size() && Depth);
  return Open;
}

/// How many arguments stand in the parenthesis \p Body opens at \p Open.
inline int argumentsAt(const std::string &Body, size_t Open) {
  const size_t End = behindParenthesis(Body, Open);
  int Depth = 0, Commas = 0;
  for (size_t I = Open; I < End; ++I) {
    Commas += Body[I] == ',' && Depth == 1;
    Depth +=
        (Body[I] == '(' || Body[I] == '{') - (Body[I] == ')' || Body[I] == '}');
  }
  return End - Open > 2 ? Commas + 1 : 0;
}

/// How many arguments the first call of \p Callee in \p Body passes, -1 where
/// it makes none.
inline int callArguments(const std::string &Body, const std::string &Callee) {
  const size_t Call = Body.find(Callee + "(");
  return Call == std::string::npos ? -1
                                   : argumentsAt(Body, Call + Callee.size());
}

/// How many arguments the only call through a pointer in \p Body passes, -1
/// where it makes none: ((type (*)(...))callee)(arguments), or
/// wrapper(((type (*)(...))callee))(arguments).
inline int pointerCallArguments(const std::string &Body) {
  size_t Callee = Body.find("(*)(");
  if (Callee == std::string::npos)
    return -1;
  // The callee's parenthesis opens before its type's.
  for (int Inside = 2; Inside && Callee;) {
    --Callee;
    Inside += (Body[Callee] == ')') - (Body[Callee] == '(');
  }
  // A target's wrapper for the call encloses the callee.
  size_t Open = behindParenthesis(Body, Callee);
  while (Open < Body.size() && Body[Open] == ')')
    ++Open;
  return argumentsAt(Body, Open);
}

} // namespace pointer_call_text_test

#endif // NEVERD_TEST_POINTERCALLTEXT_H
