//===- ReadCheck.cpp - Deterministic checks, never model grading ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ReadCheck.h"

#include "UniqueJson.h"

#include <QRegularExpression>
#include <QtNumeric>
#include <algorithm>
#include <utility>

namespace neverd::harness {
// Exclude quantities, approximations, leading zero identifiers and prose.
// An unrecognized spelling is not a conflicting integer.
bool ReadCheck::integer(const QString &text, int &value) {
  bool ok = false;
  value = text.toInt(&ok);
  return ok && text == QString::number(value);
}
bool ReadCheck::token(const QString &text) {
  static const QRegularExpression pattern(
      R"(\A[\p{L}\p{N}][\p{L}\p{N}_.-]*\z)");
  return pattern.match(text).hasMatch();
}

std::unique_ptr<ReadCheck> ReadCheck::parse(QStringView prompt) {
  // Match the entire request. A keyword in a quotation, an extra filter,
  // a unit conversion or a different output contract must not authorize
  // a billable review. Never infer an operation from file contents.
  static const QRegularExpression english(
      R"(\A(?:please\s+)?(?:use|call)\s+read_project_file\s+)"
      R"((?:on|to\s+(?:read|open))\s+(\S+?)(?:[.]\s+|\s+and\s+))"
      R"((?:(follow (?:the )?(?:references|links)(?: in order)?)[.]\s+)?)"
      R"((?:return|give|output|report) only (?:the )?)"
      R"((?:(sum|count|minimum|maximum|median) of all (?:the )?integers|)"
      R"re(value of (?:the )?JSON key "([^"\\\r\n]+)"(?: without quotes)?)[.]?\z)re",
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression chinese(
      R"(\A(?:请)?(?:先)?(?:用|使用|调用)\s*read_project_file\s*)"
      R"(读取\s*([^\s。，]+)[。，]\s*)"
      R"((?:((?:按顺序|依次)?(?:读取|跟随)(?:所有)?(?:引用|链接))[。，]\s*)?)"
      R"(只(?:输出|返回)\s*)"
      R"((?:(?:所有|全部)整数的(总和|和|个数|最小值|最大值|中位数)|)"
      R"re(JSON\s*键\s*"([^"\\\r\n]+)"\s*的值(?:，不加引号)?)。?\z)re");
  auto match = english.matchView(prompt.trimmed());
  if (!match.hasMatch())
    match = chinese.matchView(prompt.trimmed());
  if (!match.hasMatch())
    return {};
  auto query = std::make_unique<ReadCheck>();
  query->Next = match.captured(1);
  query->Follow = !match.captured(2).isEmpty();
  query->Key = match.captured(4);
  const auto op = match.captured(3).toLower();
  if (!query->Key.isEmpty())
    query->Op = Operation::Key;
  else if (op == "sum" || op == "总和" || op == "和")
    query->Op = Operation::Sum;
  else if (op == "count" || op == "个数")
    query->Op = Operation::Count;
  else if (op == "minimum" || op == "最小值")
    query->Op = Operation::Minimum;
  else if (op == "maximum" || op == "最大值")
    query->Op = Operation::Maximum;
  else if (op == "median" || op == "中位数")
    query->Op = Operation::Median;
  else
    return {};
  return query;
}

bool ReadCheck::readObject(const QString &text) {
  const auto object = parseUniqueJson(text);
  if (!object.is_object())
    return false;
  const auto selected = object.find(Key.toStdString());
  if (selected == object.end())
    return false;
  if (selected->is_number_integer()) {
    int n;
    Expected = QString::fromStdString(selected->dump());
    return integer(Expected, n);
  }
  // For identifiers, a different value from the same object is a
  // contradiction. Arbitrary prose or a refusal is not.
  if (!selected->is_string())
    return false;
  for (const auto &entry : object) {
    if (!entry.is_string())
      continue;
    const auto value = QString::fromStdString(entry.get<std::string>());
    if (token(value))
      Alternatives.insert(value);
  }
  Expected = QString::fromStdString(selected->get<std::string>());
  return Alternatives.contains(Expected);
}

bool ReadCheck::observe(const QString &id, const QString &path,
                        const QString &text) {
  if (ready() || id.isEmpty() || path != Next || Calls.contains(id) ||
      Paths.contains(path))
    return false;
  Calls.insert(id);
  Paths.insert(path);
  if (GraphTrial)
    Graph.Chain.append(EvidenceGraph::Receipt{id, path});
  if (!Column.isEmpty())
    return observeTable(text);
  const auto body = text.trimmed();
  try {
    if (Op == Operation::Key && body.startsWith(u'{'))
      return readObject(body);
    if (Op != Operation::Key && Op != Operation::Previous &&
        body.startsWith(u'[')) {
      const auto data = parseUniqueJson(body);
      if (!data.is_array() || data.empty())
        return false;
      for (const auto &v : data) {
        int n;
        if (!v.is_number_integer() ||
            !integer(QString::fromStdString(v.dump()), n))
          return false;
        if (matches(n))
          Values.append(n);
      }
      return aggregate();
    }
  } catch (const std::exception &) {
    return false;
  }
  // A referenced path must occupy the final line verbatim. Only a later
  // successful read can confirm the link. Do not follow it ourselves.
  const auto lines = body.split(u'\n');
  for (qsizetype i = 0; i < lines.size(); ++i) {
    const auto line = lines[i].trimmed();
    int value;
    if (Op != Operation::Key && integer(line, value)) {
      if (matches(value))
        Values.append(value);
      continue;
    }
    // A malformed or out-of-range number must not become a link just
    // because the model happened to open a file with that name.
    static const QRegularExpression reference(
        R"(\A[\p{L}_][\p{L}\p{N}_./-]*\z)");
    if (!Follow || i + 1 != lines.size() || !reference.match(line).hasMatch() ||
        ((Op == Operation::Key || Op == Operation::Previous) &&
         lines.size() != 1))
      return false;
    Next = line;
    return true;
  }
  return aggregate();
}

bool ReadCheck::aggregate() {
  if (Values.isEmpty())
    return false;
  qint64 value = 0;
  switch (Op) {
  case Operation::Count:
    value = Values.size();
    break;
  case Operation::Minimum:
    value = *std::min_element(Values.cbegin(), Values.cend());
    break;
  case Operation::Maximum:
    value = *std::max_element(Values.cbegin(), Values.cend());
    break;
  case Operation::Sum:
    value = Offset;
    for (const auto n : std::as_const(Values))
      if (qAddOverflow(value, qint64(n), &value))
        return false;
    break;
  case Operation::Median: {
    std::sort(Values.begin(), Values.end());
    const auto center =
        qint64(Values[(Values.size() - 1) / 2]) + Values[Values.size() / 2];
    if (center % 2)
      return false;
    value = center / 2;
    break;
  }
  case Operation::Previous:
    if (Values.size() != 1 ||
        qAddOverflow(Offset, (Subtract ? -1LL : 1LL) * Values.first(), &value))
      return false;
    break;
  case Operation::Order:
  case Operation::Lookup:
  case Operation::Rank:
  case Operation::Key:
    return false;
  }
  Expected = QString::number(value);
  return true;
}

ReadCheck::Verdict ReadCheck::check(const QString &answer) const {
  const auto text = answer.trimmed();
  if (!ready())
    return Verdict::Unknown;
  if (Expected == text)
    return Verdict::Match;
  if (Op == Operation::Order) {
    // For a list, prove that it really is a permutation before comparing
    // its order. A partial list or a change of format is not a contradiction.
    auto items = text.split(u',');
    if (items.size() != Alternatives.size())
      return Verdict::Unknown;
    for (auto &item : items)
      item = item.trimmed();
    if (QSet<QString>(items.begin(), items.end()) != Alternatives)
      return Verdict::Unknown;
    return items.join(u',') == Expected ? Verdict::Match : Verdict::Conflict;
  }
  if (!Alternatives.isEmpty())
    return Alternatives.contains(text) ? Verdict::Conflict : Verdict::Unknown;
  bool ok = false;
  const auto number = text.toLongLong(&ok);
  return ok && QString::number(number) == text ? Verdict::Conflict
                                               : Verdict::Unknown;
}
} // namespace neverd::harness
