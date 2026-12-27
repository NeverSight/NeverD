//===- ReadRelations.cpp - Exact operations on ordered read results -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Interpret only fully specified computations. The request supplies the
/// operation and column roles; files supply data, never additional rules.
//===----------------------------------------------------------------------===//
#include "CsvRows.h"
#include "ReadCheck.h"

#include <QRegularExpression>
#include <QStringList>
#include <QtNumeric>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
constexpr auto insensitive = QRegularExpression::CaseInsensitiveOption;

// Parse a single read command separately from the requested calculation.
// Do not search for a matching fragment in an otherwise unknown prompt.
QString expression(QStringView prompt, QString &path, bool &follow) {
  static const QRegularExpression english(
      R"(\A(?:please\s+)?(?:(?:use|call) read_project_file (?:on|to (?:open|read)) (\S+?)|)"
      R"(read (\S+?) (?:with|using) read_project_file))"
      R"((?:(?:\. | and )(follow (?:the |its )?(?:references?|links?|chain)(?: in order)?))?)"
      R"(\. (.+?)\.?\z)",
      insensitive);
  static const QRegularExpression chinese(
      R"(\A请?先?(?:用|使用|调用)\s*read_project_file\s*读取\s*([^\s。，]+)[。，]\s*)"
      R"((?:((?:依次|按顺序)?(?:读取|跟随)(?:所有)?(?:引用|链接))[。，]\s*)?(.+?)。?\z)");
  const auto en = english.matchView(prompt);
  if (en.hasMatch()) {
    path = en.captured(1) + en.captured(2);
    follow = !en.captured(3).isEmpty();
    return en.captured(4);
  }
  const auto zh = chinese.matchView(prompt);
  path = zh.captured(1);
  follow = !zh.captured(2).isEmpty();
  return zh.captured(3);
}
} // namespace

// Accept small cardinal words in the user's expression, not in receipts
// or assistant answers. The latter still require canonical decimal text.
bool ReadCheck::operand(const QString &text, int &value) {
  if (integer(text, value))
    return true;
  static const QStringList english{"zero",  "one",  "two", "three",
                                   "four",  "five", "six", "seven",
                                   "eight", "nine", "ten"};
  value = text.size() == 1
              ? QStringView(u"零一二三四五六七八九十").indexOf(text)
              : english.indexOf(text.toLower());
  return value >= 0;
}

std::unique_ptr<ReadCheck> ReadCheck::parseRelation(QStringView prompt,
                                                    const QString &previous) {
  auto q = std::make_unique<ReadCheck>();
  auto body = expression(prompt.trimmed(), q->Next, q->Follow);
  if (body.isEmpty())
    return {};

  // Arithmetic references the previous public value, not the model's
  // reasoning or an assumed correct result of a previous calculation.
  static const QRegularExpression cross(
      R"(\A(?:multiply (?:your |the )?previous answer by (-?\d+|[a-z]+),? (?:then |and ))?)"
      R"((add|subtract) (?:the )?(?:file value|number in (?:this |the )?file))"
      R"(( (?:to|from) (?:your |the )?previous answer)?\. (?:return|give|output) only (?:the )?integer\z)",
      insensitive);
  static const QRegularExpression crossZh(
      R"(\A把(?:上次|上一轮)的?(?:答案|回答)(?:乘以?\s*(-?\d+|[一二三四五六七八九十])\s*再)?)"
      R"((加上|减去)(?:本次)?文件(?:里|中)的(?:数|整数)，只(?:输出|返回)整数\z)");
  auto calc = cross.match(body);
  if (calc.hasMatch()) {
    // Either multiply first, or state the direction of the operation.
    const auto tail = calc.captured(3).toLower();
    if (calc.captured(1).isEmpty() == tail.isEmpty() ||
        (!tail.isEmpty() &&
         tail.startsWith(" to ") !=
             (calc.captured(2).compare("add", Qt::CaseInsensitive) == 0)))
      return {};
  } else
    calc = crossZh.match(body);
  if (calc.hasMatch()) {
    int factor = 1;
    const auto scale = calc.captured(1);
    int prior;
    if ((!scale.isEmpty() && !operand(scale, factor)) ||
        !integer(previous, prior))
      return {};
    q->Op = Operation::Previous;
    q->Offset = qint64(prior) * factor;
    const auto sign = calc.captured(2).toLower();
    q->Subtract = sign == "subtract" || sign == "减去";
    return q;
  }

  static const QRegularExpression reduce(
      R"(\A(?:add|sum) (?:only )?(\w+) marked ([\w.-]+))"
      R"((?:, then (deduct|subtract|add) (?:the )?(\w+)(?: once)?)?)"
      R"(\. (?:reply with|return only|give only) (?:the )?integer\z)",
      insensitive);
  const auto marked = reduce.match(body);
  if (marked.hasMatch()) {
    q->Column = marked.captured(1);
    q->Equal = marked.captured(2);
    q->Parameter = marked.captured(4);
    q->Subtract = marked.captured(3).toLower() != "add";
    return q;
  }

  static const QRegularExpression direct(
      R"(\A(?:(?:return|give|report|output) only (?:the )?|只(?:返回|输出)\s*)(.+)\z)",
      insensitive);
  body = direct.match(body).captured(1);
  if (body.isEmpty())
    return {};

  static const QRegularExpression numeric(
      R"(\A(largest|smallest|maximum of|minimum of|sum of|count of|median of) )"
      R"(integers? (not divisible by|divisible by|above|below) (-?\d+|[a-z]+)\z)",
      insensitive);
  static const QRegularExpression numericZh(
      R"(\A(不能被|能被|大于|小于)\s*(-?\d+|[零一二三四五六七八九十])\s*(整除)?的整数的(最大值|最小值|和|总和|个数|中位数)\z)");
  const auto en = numeric.match(body);
  const auto zh = numericZh.match(body);
  if (en.hasMatch() || zh.hasMatch()) {
    const auto op = en.captured(1).toLower() + zh.captured(4);
    const auto test = en.captured(2).toLower() + zh.captured(1);
    if (!operand(en.captured(3) + zh.captured(2), q->Threshold))
      return {};
    if (op == "largest" || op == "maximum of" || op == "最大值")
      q->Op = Operation::Maximum;
    else if (op == "smallest" || op == "minimum of" || op == "最小值")
      q->Op = Operation::Minimum;
    else if (op == "count of" || op == "个数")
      q->Op = Operation::Count;
    else if (op == "median of" || op == "中位数")
      q->Op = Operation::Median;
    if (test == "above" || test == "大于")
      q->Filter = Test::Above;
    else if (test == "below" || test == "小于")
      q->Filter = Test::Below;
    else
      q->Filter = test == "不能被" || test == "not divisible by"
                      ? Test::Remainder
                      : Test::Divisible;
    const bool modulo =
        q->Filter == Test::Remainder || q->Filter == Test::Divisible;
    if ((modulo && q->Threshold <= 0) ||
        (zh.hasMatch() && modulo != !zh.captured(3).isEmpty()))
      return {};
    return q;
  }

  // A projection with an equality condition is a lookup only when its
  // key resolves uniquely. Never choose the first of several matches.
  static const QRegularExpression select(
      R"re(\A(sum of )?([\p{L}_][\p{L}\p{N}_]*) where ([\p{L}_][\p{L}\p{N}_]*) (?:=|equals) )re"
      R"re((?:"([^"\\]+)"|((?:the |your )?previous answer))\z)re",
      insensitive);
  static const QRegularExpression selectZh(
      R"re(\A(?:当)?([\p{L}_][\p{L}\p{N}_]*?)\s*(?:等于|=)\s*(?:"([^"\\]+)"|(上次的?答案))时的?\s*)re"
      R"(([\p{L}_][\p{L}\p{N}_]*?)(的总和)?\z)");
  const auto pick = select.match(body);
  const auto pickZh = selectZh.match(body);
  if (pick.hasMatch() || pickZh.hasMatch()) {
    if (pick.captured(1).isEmpty() && pickZh.captured(5).isEmpty())
      q->Op = Operation::Lookup;
    q->Column = pick.captured(2) + pickZh.captured(4);
    q->Where = pick.captured(3) + pickZh.captured(1);
    q->Equal = pick.captured(4) + pickZh.captured(2);
    q->ExplicitKey = !q->Equal.isEmpty();
    if (!q->ExplicitKey)
      q->Equal = previous;
    if (!token(q->Equal))
      return {};
    return q;
  }

  static const QRegularExpression order(
      R"(\A(\w+) sorted by (\w+) (ascending|descending), comma-separated\z)",
      insensitive);
  static const QRegularExpression orderZh(
      R"(\A按\s*([\p{L}_][\p{L}\p{N}_]*?)\s*(升序|降序)排列的\s*([\p{L}_][\p{L}\p{N}_]*)，用英文逗号分隔\z)");
  const auto list = order.match(body);
  const auto listZh = orderZh.match(body);
  if (list.hasMatch() || listZh.hasMatch()) {
    q->Column = list.captured(1) + listZh.captured(3);
    q->By = list.captured(2) + listZh.captured(1);
    q->Ascending = list.captured(3).toLower() == "ascending" ||
                   listZh.captured(2) == "升序";
    q->Op = Operation::Order;
    return q;
  }

  static const QRegularExpression rank(
      R"(\A(\w+) with (?:the )?(?:(second|third) )?(highest|lowest|largest|smallest) (\w+))"
      R"((?: excluding the entry marked (\w+))?\z)",
      insensitive);
  static const QRegularExpression elapsed(
      R"(\A(\w+) of the (fastest|slowest) (?:entry|runner|participant|finisher))"
      R"((?: who did not incur (?:a |an )?(\w+))?\z)",
      insensitive);
  const auto ranked = rank.match(body);
  const auto timed = elapsed.match(body);
  if (!ranked.hasMatch() && !timed.hasMatch())
    return {};
  q->Op = Operation::Rank;
  q->Column = ranked.captured(1) + timed.captured(1);
  q->By = ranked.captured(4);
  q->Parameter = ranked.captured(5) + timed.captured(3);
  q->Duration = timed.hasMatch();
  const auto position = ranked.captured(2).toLower();
  q->Position = position == "third" ? 3 : position == "second" ? 2 : 1;
  const auto direction =
      ranked.captured(3).toLower() + timed.captured(2).toLower();
  q->Ascending = direction == "lowest" || direction == "smallest" ||
                 direction == "fastest";
  return q;
}

bool ReadCheck::matches(int value) const {
  switch (Filter) {
  case Test::All:
    return true;
  case Test::Below:
    return value < Threshold;
  case Test::Above:
    return value > Threshold;
  case Test::Divisible:
    return value % Threshold == 0;
  case Test::Remainder:
    return value % Threshold != 0;
  }
  return false;
}

bool ReadCheck::observeTable(const QString &text) {
  // Intermediate files may bind one requested operand before the path.
  // Do not follow a link here or treat an arbitrary comment as a binding.
  if (!text.contains(u',')) {
    static const QRegularExpression ref(
        R"(\A(?:(\w+)(?::\s*|[ \t]+)([\p{L}\p{N}_.-]+)\r?\n)?)"
        R"(([\p{L}_][\p{L}\p{N}_./-]*)\z)");
    const auto source = ref.match(text.trimmed());
    if (!Follow || !source.hasMatch())
      return false;
    if (!source.captured(1).isEmpty()) {
      if (source.captured(1) != Parameter || !Binding.isEmpty())
        return false;
      Binding = source.captured(2);
    }
    Next = source.captured(3);
    return true;
  }
  if (!Parameter.isEmpty() && Binding.isEmpty())
    return false;
  QJsonArray rows;
  if (!parseCsvRows(text, rows) || rows.size() < 2)
    return false;
  QStringList fields;
  const auto header = rows.first().toArray();
  QSet<QString> seen;
  for (const auto &v : header) {
    const auto field = v.toString();
    if (!token(field) || seen.contains(field.toCaseFolded()))
      return false;
    fields.append(field);
    seen.insert(field.toCaseFolded());
  }
  auto out = fields.indexOf(Column);
  auto key = fields.indexOf(Where);
  auto by = fields.indexOf(By);
  if (Op == Operation::Sum && Where.isEmpty()) {
    // "X marked Y" has no named predicate column. Accept exactly one
    // other column; do not choose among several plausible flags.
    if (fields.size() != 2)
      return false;
    if (out < 0 && Column.endsWith(u's'))
      out = fields.indexOf(Column.chopped(1));
    key = 1 - out;
  }
  if (Duration) {
    if (fields.size() != 2 || out < 0)
      return false;
    by = 1 - out;
    const auto &unit = fields.at(by);
    if (unit != "seconds" && unit != "milliseconds" && unit != "minutes")
      return false;
  }
  const bool select = Op == Operation::Sum || Op == Operation::Lookup;
  if (out < 0 || (select ? key < 0 || key == out : by < 0 || by == out))
    return false;

  if (GraphTrial) {
    Graph.From = {fields.at(key), key + 1};
    Graph.To = {fields.at(out), out + 1};
    Graph.Rows = rows.size() - 1;
  }
  QList<std::pair<int, QString>> sorted;
  QString selected;
  for (qsizetype i = 1; i < rows.size(); ++i) {
    const auto row = rows.at(i).toArray();
    const auto value = row.at(out).toString();
    if (select) {
      const auto field = row.at(key).toString();
      if (!token(field))
        return false;
      if (Op == Operation::Sum) {
        int n;
        if (!integer(value, n))
          return false;
        if (field == Equal)
          Values.append(n);
      } else {
        if (!token(value))
          return false;
        Alternatives.insert(value);
        if (Discourse) {
          // The two projected domains intersect if a key is also a
          // destination, in either arrival order (including a self-loop).
          if (GraphTrial && !Graph.SharedRoles)
            Graph.SharedRoles =
                Alternatives.contains(field) || Graph.Outgoing.contains(value);
          // Other rows may be cited as context. A duplicate source cannot
          // establish such a fact, even when both outputs are identical.
          const EvidenceGraph::Edge edge{value, i + 1};
          Graph.Outgoing.insert(field, Graph.Outgoing.contains(field)
                                           ? EvidenceGraph::Edge{}
                                           : edge);
        }
        if (!GraphTrial && field == Equal) {
          if (!selected.isEmpty())
            return false;
          selected = value;
        }
      }
      continue;
    }
    int score;
    if (!token(value) || Alternatives.contains(value) ||
        !integer(row.at(by).toString(), score) || (Duration && score <= 0))
      return false;
    Alternatives.insert(value);
    if (Discourse)
      Graph.Outgoing.insert(value,
                            EvidenceGraph::Edge{row.at(by).toString(), i + 1});
    if (value != Binding)
      sorted.append({score, value});
  }
  if (Op == Operation::Lookup) {
    // Resolve the requested edge only after seeing all rows. Never
    // choose the first duplicate, or search backwards from an answer.
    Expected = GraphTrial ? Graph.Outgoing.value(Equal).Target : selected;
    return ready();
  }
  if (Op == Operation::Sum) {
    if (!Binding.isEmpty()) {
      int n;
      if (!integer(Binding, n))
        return false;
      Offset = Subtract ? -qint64(n) : qint64(n);
    }
    return aggregate();
  }
  if (sorted.size() < Position ||
      (!Binding.isEmpty() && !Alternatives.contains(Binding)))
    return false;
  std::sort(sorted.begin(), sorted.end(), [this](const auto &a, const auto &b) {
    return Ascending ? a.first < b.first : a.first > b.first;
  });
  // Without an explicit tiebreaker no row order is authoritative.
  for (qsizetype i = 1; i < sorted.size(); ++i)
    if (sorted.at(i - 1).first == sorted.at(i).first)
      return false;
  if (Op == Operation::Rank)
    Expected = sorted.at(Position - 1).second;
  else {
    QStringList order;
    for (const auto &entry : std::as_const(sorted))
      order.append(entry.second);
    Expected = order.join(u',');
  }
  return true;
}
} // namespace neverd::harness
