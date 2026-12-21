//===- CountCertificate.cpp - Bounded integer counts ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the entire declared domain, not an interpretation supplied by a
/// generated program. Never evaluate free text as source code.
//===----------------------------------------------------------------------===//
#include "CountCertificate.h"

#include "Config.h"

#include <QList>
#include <QRegularExpression>
#include <QString>
#include <limits>
#include <utility>

namespace neverd::harness {
namespace {
// Even the sum of a product per input character fits signed arithmetic.
static_assert(qint64{kCountMagnitude} * kCountMagnitude <=
              std::numeric_limits<qint64>::max() / kCountQueryCharacters);

struct Range {
  int Low, High, Current;
};
struct Factor {
  qsizetype Index = -1;
  int Literal = 1;

  qint64 value(const QList<Range> &ranges) const {
    return Index < 0 ? Literal : ranges[Index].Current;
  }
};
struct Term {
  int Sign;
  Factor Left, Right;
};
struct Constraint {
  QList<Term> Terms;
  QString Relation;

  bool holds(const QList<Range> &ranges) const {
    qint64 delta = 0;
    for (const auto &term : Terms)
      delta += term.Sign * term.Left.value(ranges) * term.Right.value(ranges);
    if (Relation == "=" || Relation == "==")
      return delta == 0;
    if (Relation == "!=")
      return delta != 0;
    if (Relation == "<")
      return delta < 0;
    if (Relation == ">")
      return delta > 0;
    if (Relation == "<=")
      return delta <= 0;
    return Relation == ">=" && delta >= 0;
  }
};

bool integer(QStringView token, int &value) {
  bool ok = false;
  value = token.toInt(&ok);
  return ok && value >= -kCountMagnitude && value <= kCountMagnitude;
}

// Sums and differences of literals, variables and two-factor products.
// Compile both sides into a single signed sum. No implicit multiplication,
// partial matches, rounding, operator precedence guesses or unbound names.
bool appendSide(QStringView side, int sign, const QString &names,
                QList<Term> &terms) {
  static const QRegularExpression term(
      R"(\A([+-]?)\s*([a-z]|[0-9]+)(?:\s*\*\s*([a-z]|[0-9]+))?)");
  auto factor = [&](QStringView token, Factor &out) {
    if (token.isEmpty())
      return true;
    if (token.front().isDigit())
      return integer(token, out.Literal);
    out.Index = names.indexOf(token);
    return out.Index >= 0;
  };
  side = side.trimmed();
  if (side.isEmpty())
    return false;
  bool first = true;
  while (!side.isEmpty()) {
    const auto m = term.matchView(side);
    if (!m.hasMatch() || (!first && m.capturedLength(1) == 0))
      return false;
    Term part{m.capturedView(1) == u"-" ? -sign : sign, {}, {}};
    if (!factor(m.capturedView(2), part.Left) ||
        !factor(m.capturedView(3), part.Right))
      return false;
    terms.append(part);
    first = false;
    side = side.sliced(m.capturedEnd()).trimmed();
  }
  return true;
}
} // namespace

std::optional<CountCertificate> certifyCount(QStringView prompt) {
  if (prompt.size() > kCountQueryCharacters)
    return std::nullopt;
  // Explicit count-only syntax. Extra instructions, missing bounds and
  // unknown operators must stay on the ordinary chat path.
  constexpr QStringView english = u"Count integer solutions:";
  constexpr QStringView chinese = u"整数解有多少组：";
  if (prompt.startsWith(english, Qt::CaseInsensitive))
    prompt = prompt.sliced(english.size());
  else if (prompt.startsWith(chinese))
    prompt = prompt.sliced(chinese.size());
  else
    return std::nullopt;
  for (const auto ending :
       {QStringView(u". Integer only."), QStringView(u"。只输出整数。")})
    if (prompt.endsWith(ending, Qt::CaseInsensitive)) {
      prompt.chop(ending.size());
      break;
    }
  auto text = prompt.toString();
  text.replace(u'≤', "<=")
      .replace(u'≥', ">=")
      .replace(u'≠', "!=")
      .replace(u'×', u'*')
      .replace(u'−', u'-')
      .replace(u'，', u',');
  static const QRegularExpression bound(
      R"(\A(-?[0-9]+)\s*<=\s*([a-z])\s*<=\s*(-?[0-9]+)\z)");
  static const QRegularExpression relation(R"(<=|>=|!=|==|=|<|>)");
  QString names;
  QList<Range> ranges;
  QList<Constraint> rules;
  int population = 1;
  qsizetype visits = 0;
  for (auto clause : QStringView(text).split(u',')) {
    clause = clause.trimmed();
    const auto m = bound.matchView(clause);
    if (m.hasMatch()) {
      int low, high;
      const auto name = m.capturedView(2);
      if (!rules.isEmpty() || names.contains(name) ||
          !integer(m.capturedView(1), low) ||
          !integer(m.capturedView(3), high) || low > high)
        return std::nullopt;
      const int width = high - low + 1;
      if (population > kCountPopulation / width)
        return std::nullopt;
      population *= width;
      names.append(name);
      ranges.append({low, high, low});
      continue;
    }
    const auto op = relation.matchView(clause);
    Constraint rule;
    if (ranges.isEmpty() || !op.hasMatch() ||
        !appendSide(clause.left(op.capturedStart()), 1, names, rule.Terms) ||
        !appendSide(clause.sliced(op.capturedEnd()), -1, names, rule.Terms))
      return std::nullopt;
    rule.Relation = op.captured();
    visits += rule.Terms.size();
    if (visits > kCountTermVisits / population)
      return std::nullopt;
    rules.append(rule);
  }
  if (rules.isEmpty())
    return std::nullopt;

  int valid = 0;
  for (int i = 0; i < population; ++i) {
    bool accepted = true;
    for (const auto &rule : std::as_const(rules))
      if (!rule.holds(ranges)) {
        accepted = false;
        break;
      }
    valid += accepted;
    for (auto &range : ranges) {
      if (++range.Current <= range.High)
        break;
      range.Current = range.Low;
    }
  }
  // The complement protocol requires at least one rejection.
  if (valid == population)
    return std::nullopt;
  return CountCertificate{population, valid};
}
} // namespace neverd::harness
