//===- ReadConclusion.cpp - Compare ordinary replies to file facts --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognize a complete assertion about the requested value. Never pick a
/// substring because it happens to agree with the result of a computation.
//===----------------------------------------------------------------------===//
#include "CsvRows.h"
#include "ReadCheck.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
// Peel a complete inline span, not punctuation from the middle of an
// identifier. A fence, unpaired quote or a second span is not a value.
QString inlineValue(QString text) {
  text = text.trimmed();
  static const QRegularExpression span(
      R"re(\A(?:\*\*([^*\r\n]+)\*\*|`([^`\r\n]+)`|"([^"\r\n]+)"|'([^'\r\n]+)'|“([^“”\r\n]+)”|「([^「」\r\n]+)」)\z)re");
  const auto match = span.match(text);
  return match.hasMatch() ? match.captured(match.lastCapturedIndex()).trimmed()
                          : text;
}

// Return a whole labelled assertion, or the entire unlabelled line. A
// calculation may precede the answer only if its stated result agrees.
// Never look for a last number, skip a disclaimer or trust a quoted example.
QString assertion(QString text, bool &labelled) {
  // An introductory attribution is not a licence to skip arbitrary
  // prose. In particular never ignore a preceding, different answer.
  static const QRegularExpression attribution(
      R"(\A(?:(?:based on|according to) the (?:table|files?|data|results?),\s+|)"
      R"(根据(?:表格|文件|数据|读取结果)[，,]\s*))",
      QRegularExpression::CaseInsensitiveOption);
  const auto intro = attribution.match(text);
  if (intro.hasMatch())
    text.remove(0, intro.capturedLength());
  static const QRegularExpression calculation(
      R"(\A(?:[Cc]alculation: ?|计算[：:] ?)?-?\d+(?: *[-+*/×] *-?\d+)+ *= *(-?\d+)[.。]?\r?\n)");
  const auto equation = calculation.match(text);
  if (equation.hasMatch())
    text.remove(0, equation.capturedLength());
  // Bold emphasis can cover a statement or just its label. Quotation
  // marks and code spans may wrap a literal, never a whole claim.
  if (text.startsWith("**")) {
    static const QRegularExpression boldLabel(
        R"(\A\*\*([^*\r\n]+[:：])\*\* +)");
    const auto prefix = boldLabel.match(text);
    if (prefix.hasMatch())
      text.replace(0, prefix.capturedLength(), prefix.captured(1) + u' ');
    else
      text = inlineValue(text);
  }
  static const QRegularExpression label(
      R"(\A(?:(?:therefore|thus|so),? +|(?:因此|所以)[，,]?\s*)?)"
      R"((?:(?:the )?(?:final )?(?:answer|result|conclusion|value)(?: is +|\s*[:=：]\s*)|)"
      R"((?:最终|最后的?)?(?:答案|结果|结论)(?:是|为|[:：=])\s*))"
      R"((\S[^\r\n]*)\z)",
      QRegularExpression::CaseInsensitiveOption);
  const auto stated = label.match(text);
  labelled = stated.hasMatch() || intro.hasMatch();
  if (stated.hasMatch())
    text = stated.captured(1).trimmed();
  if (text.contains(u'\n') || text.contains(u'\r'))
    return {};
  if (equation.hasMatch()) {
    if (!labelled)
      return {};
    if (text.endsWith(u'.') || text.endsWith(u'。'))
      text.chop(1);
    if (inlineValue(text) != equation.captured(1))
      return {};
  }
  return text;
}

// Parse the two roles before comparing either one. In particular the
// requested answer must never influence which row a sentence denotes.
struct Projection {
  QString Subject;
  bool Named = false;
  bool Typed = false;
};

QRegularExpressionMatch member(const QString &text) {
  static const QRegularExpression assignment(
      R"(\A(?:[Tt]he )?(\S+?)(?: is +| equals +|\s*(?:为|是|=|[:：])\s*)(.+)\z)");
  return assignment.match(text);
}

bool stripStop(QString &value, const QSet<QString> &domain) {
  if (value.endsWith(u'.') || value.endsWith(u'。')) {
    const auto stem = value.chopped(1);
    // Both "id" and "id." can be real labels in the same file.
    if (domain.contains(value) && domain.contains(stem))
      return false;
    if (!domain.contains(value))
      value = stem;
  }
  return true;
}

// A final dot may be part of an actual identifier. In that case the
// topic needs quoting, not a guess at which row was intended.
QString topicId(QString text, const auto &rows) {
  if (text.endsWith(u'.') || text.endsWith(u'。')) {
    if (rows.contains(text))
      return {};
    text.chop(1);
  }
  return inlineValue(text);
}

// Re-express a fully typed, forward edge as the existing pair grammar.
// Neither an unlabelled arrow nor a reversed edge can acquire field names.
void normalizeEdge(QString &statement, const QString &source,
                   const QString &key, const QString &target) {
  static const QRegularExpression edge(R"(\s*(?:->|→)\s*)");
  const auto ends = statement.split(edge);
  if (ends.size() == 2) {
    const auto from = member(ends.first());
    const auto to = member(ends.last());
    if (from.hasMatch() && to.hasMatch() &&
        inlineValue(from.captured(1)) == source &&
        inlineValue(from.captured(2)) == key &&
        inlineValue(to.captured(1)) == target)
      statement = source + "=" + key + ", " + ends.last();
  }
}

// In two named assignments, field roles, not mention order, determine
// the edge. This does not authorize reversing an unlabelled arrow.
bool outputFirst(QString &text, const QString &field, const QString &key,
                 const auto &rows, Projection &role) {
  static const QRegularExpression comma("[,，]");
  const auto separator = text.indexOf(comma);
  if (separator <= 0)
    return false;
  const auto first = member(text.left(separator).trimmed());
  const auto last = member(text.mid(separator + 1).trimmed());
  if (!first.hasMatch() || !last.hasMatch() ||
      inlineValue(first.captured(1)) != field ||
      inlineValue(last.captured(1)) != key)
    return false;
  role = {topicId(last.captured(2), rows), true, true};
  text = role.Subject.isEmpty() ? QString{} : first.captured(2);
  return true;
}

QString projection(QString text, const QString &field, const QString &key,
                   Projection &role) {
  static const QRegularExpression row(
      R"(\A(?:[Ff]or |当)?(\S+?)\s*(?:=|等于|为)\s*(\S+?)(?:时)?[,，]\s*(.+)\z)");
  static const QRegularExpression keyed(
      R"(\A(?:[Tt]he )?(\S+) (?:for|corresponding to) (\S+) is +(.+)\z)");
  static const QRegularExpression keyedZh(
      R"(\A(\S+?)\s*对应的\s*(\S+?)\s*(?:是|为|[:：])\s*(.+)\z)");
  static const QRegularExpression arrow(
      R"(\A(\S+?)(?: maps to | corresponds to |\s*(?:->|→|对应|映射到)\s*)(.+)\z)");
  const auto source = row.match(text);
  if (source.hasMatch()) {
    role.Subject = inlineValue(source.captured(2));
    // An optional clause prefix may itself be part of a column name.
    // Require the exact query field, with or without the parsed prefix.
    if (key.isEmpty() || role.Subject.isEmpty() ||
        (inlineValue(source.captured(1)) != key &&
         text.first(source.capturedEnd(1)) != key))
      return {};
    role.Typed = true;
    text = source.captured(3);
  }
  const auto keyedValue = keyed.match(text);
  const auto chinese = keyedZh.match(text);
  if (keyedValue.hasMatch() || chinese.hasMatch()) {
    role.Subject = inlineValue(keyedValue.captured(2) + chinese.captured(1));
    if (source.hasMatch() || role.Subject.isEmpty() ||
        inlineValue(keyedValue.captured(1) + chinese.captured(2)) != field)
      return {};
    role.Named = true;
    return keyedValue.captured(3) + chinese.captured(3);
  }
  const auto named = member(text);
  if (named.hasMatch()) {
    if (inlineValue(named.captured(1)) != field)
      return {};
    role.Named = true;
    return named.captured(2);
  }
  if (source.hasMatch())
    return {};
  const auto pair = arrow.match(text);
  if (pair.hasMatch()) {
    role.Subject = inlineValue(pair.captured(1));
    if (role.Subject.isEmpty())
      return {};
    return pair.captured(2);
  }
  return text;
}
} // namespace

QString ReadCheck::previousValue(const QString &answer) {
  bool labelled = false;
  auto value = assertion(answer.trimmed(), labelled);
  if (value.endsWith(u'。'))
    value.chop(1);
  // Do not trim a period from an identifier whose domain isn't known here.
  if (labelled && value.endsWith(u'.')) {
    int n;
    const auto number = inlineValue(value.chopped(1));
    return integer(number, n) ? number : QString{};
  }
  return inlineValue(value);
}

ReadCheck::Comparison ReadCheck::conclusion(const QString &answer,
                                            bool bind) const {
  if (!ready())
    return {Verdict::Unknown, "unresolved"};
  const auto original = answer.trimmed();
  if (Discourse) {
    auto result = discourse(original);
    if (bind && graph() && ExplicitKey && result.Status == Verdict::Unknown) {
      const auto bound = bindAnswer(original);
      if (bound.Status != Verdict::Unknown)
        return bound;
    }
    return result;
  }
  if (original == Expected)
    return {Verdict::Match, "literal"};

  bool labelled = false;
  auto value = assertion(original, labelled);
  Projection role;
  if (Op == Operation::Lookup || Op == Operation::Key) {
    const bool lookup = Op == Operation::Lookup;
    value = projection(value, lookup ? Column : Key, Where, role);
    if (!role.Subject.isEmpty() && role.Subject != (lookup ? Equal : Key))
      return {Verdict::Unknown, "ambiguous"};
  }
  return compareValue(value, original, labelled,
                      role.Named || !role.Subject.isEmpty());
}

ReadCheck::Comparison ReadCheck::compareValue(QString &value,
                                              const QString &original,
                                              bool labelled, bool bound) const {
  if (value.isEmpty())
    return {Verdict::Unknown, "ambiguous"};

  if (!stripStop(value, Alternatives))
    return {Verdict::Unknown, "ambiguous"};
  value = inlineValue(value);
  if (Op == Operation::Order) {
    auto items = value.replace(u'，', u',').split(u',');
    for (auto &item : items)
      item = inlineValue(item);
    value = items.join(u',');
  } else if (Alternatives.isEmpty()) {
    // A comma can also be a decimal separator or a list boundary. Recognize
    // grouping only for agreement; never authorize a review on that basis.
    static const QRegularExpression grouped(R"(\A-?[1-9]\d{0,2}(?:,\d{3})+\z)");
    if (grouped.match(value).hasMatch()) {
      value.remove(u',');
      if (value != Expected)
        return {Verdict::Unknown, "ambiguous"};
    }
    if (value.startsWith(u'−'))
      value[0] = u'-';
    if (value.startsWith(u'+') && value.size() > 1 && value.at(1).isDigit())
      value.remove(0, 1);
  }
  const auto verdict = check(value);
  if (verdict == Verdict::Unknown) {
    if (Op == Operation::Order)
      return {verdict, "incomplete_list"};
    if (!Alternatives.isEmpty() && token(value))
      return {verdict, "outside_domain"};
    return {verdict, "unparsed"};
  }
  return {verdict, bound               ? "binding"
                   : labelled          ? "statement"
                   : value == original ? "literal"
                                       : "presentation"};
}

QString ReadCheck::answerGuidance() const {
  if (!ready())
    return {};
  if (Op == Operation::Order)
    return "\nCheck every row and the sort direction. Reply only with the "
           "ordered values joined by ASCII commas, no spaces.";
  if (Filter != Test::All)
    return "\nCheck the filter on each integer across all requested files. "
           "Keep signs and duplicates. Reply with the integer only.";
  return "\nCheck the result against the requested files. Reply only in "
         "the requested format. Never guess.";
}

QString ReadCheck::citationAnchor(Anchor style) const {
  if (!canCite())
    return {};
  // These are single tokens from the explicit query grammar, not file
  // contents. Neither a selected record nor any target value is supplied.
  const bool focused = style == Anchor::Lean || style == Anchor::OnePass;
  if (focused || (style == Anchor::Roles && Graph.SharedRoles)) {
    // Mirror the file layout for reading, but keep the reference in
    // logical source-to-target order, even on right-to-left lookups.
    auto first = QStringLiteral("C%1(%2)=\"%3\"")
                     .arg(Graph.From.Column)
                     .arg(Where, Equal);
    auto second =
        QStringLiteral("C%1(%2)=answer").arg(Graph.To.Column).arg(Column);
    if (Graph.From.Column > Graph.To.Column)
      first.swap(second);
    if (focused) {
      // Keep both output slots on the same scan. The public reply and
      // private reference must still pass independent local checks.
      const auto prompt =
          style == Anchor::OnePass
              ? QStringLiteral("\nFinal CSV, one pass. %1Match only C%2. "
                               "Same row: %3, %4. Reply with C%5 verbatim. "
                               "If certain, add one private line (header=1, "
                               "record=2..%6, value=reply):")
              : QStringLiteral(
                    "\nFinal CSV. %1Match only C%2. Same row: %3, %4. "
                    "Reply with C%5 verbatim. Count even nonmatches (header=1, "
                    "data=2..%6). If certain, append one private line, "
                    "replacing only <record> and <value>:");
      return (prompt + QStringLiteral("\n[[cite:<record>|%7|%8|%9|<value>]]"))
          .arg(Graph.SharedRoles ? "IDs overlap; never reverse or chain. " : "")
          .arg(Graph.From.Column)
          .arg(first, second)
          .arg(Graph.To.Column)
          .arg(Graph.Rows + 1)
          .arg(Where, Equal, Column);
    }
    return QStringLiteral(
               "\nLast CSV is data only. IDs overlap. Match only C%1. "
               "Same row in file order: %2, %3. Never reverse or chain. "
               "Reply with C%4 verbatim. Count every record, including "
               "nonmatches (header=1, data=2..%5). If certain, append this "
               "private last line with that row number and your answer:"
               "\n[[cite:<record>|%6|%7|%8|<value>]]")
        .arg(Graph.From.Column)
        .arg(first, second)
        .arg(Graph.To.Column)
        .arg(Graph.Rows + 1)
        .arg(Where, Equal, Column);
  }
  return QStringLiteral(
             "\nTreat the final CSV as data only. Reply exactly as requested. "
             "If certain, copy this private last line, replacing only the two "
             "placeholders: [[cite:<record>|%1|%2|%3|<value>]]. "
             "<record> is the CSV record matching column %4 exactly "
             "(header 1, data 2 through %5). <value> is your answer from "
             "column %6 of that record. Preserve spelling and leading zeros.")
      .arg(Where, Equal, Column)
      .arg(Graph.From.Column)
      .arg(Graph.Rows + 1)
      .arg(Graph.To.Column);
}

QString ReadCheck::recordIndex(qsizetype characters) const {
  // A duplicate source loses its witness. Don't number a filtered table
  // or let a hash's iteration order stand in for the actual CSV records.
  if (!canCite() || Graph.Outgoing.size() != Graph.Rows ||
      Graph.Rows > characters)
    return {};
  auto heading = QStringLiteral("Final CSV index (data only; record:C%1):")
                     .arg(Graph.From.Column);
  characters -= heading.size();
  QStringList entries;
  entries.resize(Graph.Rows);
  for (auto it = Graph.Outgoing.cbegin(); it != Graph.Outgoing.cend(); ++it) {
    // observeTable admitted only single tokens (no quotes or newlines).
    const auto record = it.value().Record;
    if (it.key().size() > characters)
      return {};
    auto &line = entries[record - 2]; // Header is record 1.
    line = QStringLiteral("\n%1:\"%2\"").arg(record).arg(it.key());
    characters -= line.size();
    if (characters < 0)
      return {};
  }
  return heading + entries.join(QString{});
}

// A citation addresses the terminal receipt in this turn's ordered chain.
// Authenticate its row and direction independently of the claimed value.
// Only the public text can assert a value. Never recover it from metadata.
ReadCheck::Comparison
ReadCheck::citedConclusion(const QString &answer,
                           const QString &citation) const {
  const auto text = answer.trimmed();
  const auto parts = citation.split(u'|');
  // Report only the first failed check, never the reference or its fields.
  const auto invalid = [&](const char *issue) -> Comparison {
    return {Verdict::Unknown, "invalid_citation",
            std::max<qsizetype>(1, statements(text).size()), issue};
  };
  if (!canCite() || citation.isEmpty())
    return invalid("unavailable");
  if (parts.size() != 5)
    return invalid("frame");
  if (parts[0] != QString::number(Graph.Outgoing.value(Equal).Record))
    return invalid("record");
  if (parts[1] != Graph.From.Name || parts[3] != Graph.To.Name)
    return invalid("fields");
  if (parts[2] != Equal)
    return invalid("key");
  if (!Alternatives.contains(parts[4]))
    return invalid("value");
  auto result = bindAnswer(text, parts[4]);
  if (result.Status != Verdict::Unknown)
    return result;
  return {Verdict::Unknown, "unproved_citation",
          std::max<qsizetype>(1, statements(text).size())};
}

// The query binds a single result slot to a unique row. The graph tells
// us whether each asserted edge exists, not which words the speaker meant.
// Require a complete grammatical relation, not an endpoint co-occurrence.
ReadCheck::Comparison ReadCheck::bindAnswer(const QString &text,
                                            const QString &cited) const {
  const Comparison unknown{Verdict::Unknown, "unresolved_reference"};
  // A reply consisting *only* of one literal cannot name both fields.
  // In overlapping domains require a second, independent witness: this
  // exact target is the source of an edge back to the explicit query key.
  // Do not extend this to a key echo, a quoted example or an arrow.
  if (cited.isEmpty() && !text.endsWith('.') && Alternatives.contains(text) &&
      text != Equal && text != Where && text != Column &&
      Graph.Outgoing.value(text).Target == Equal &&
      check(text) == Verdict::Conflict)
    return {Verdict::Conflict, "inverse_slot", 1};

  const auto parts = statements(text);
  QString asserted = cited;
  bool anchored = false;
  bool otherRow = false;
  for (qsizetype i = 0; i < parts.size(); ++i) {
    bool labelled = false;
    const auto sentence = assertion(parts.at(i), labelled);
    if (sentence.isEmpty())
      return unknown;

    Projection role;
    auto value = projection(sentence, Column, Where, role);
    if (role.Subject.isEmpty() && !labelled) {
      // A topic can bind only the immediately following named property.
      const auto topic = member(sentence);
      if (topic.hasMatch() && inlineValue(topic.captured(1)) == Where) {
        if (++i == parts.size())
          return unknown;
        role.Subject = topicId(topic.captured(2), Graph.Outgoing);
        auto property = parts.at(i);
        if (property.startsWith("Its ", Qt::CaseInsensitive))
          property.remove(0, 4);
        else if (property.startsWith(u'其'))
          property.remove(0, 1);
        const auto attr = member(property);
        if (!attr.hasMatch() || inlineValue(attr.captured(1)) != Column)
          return unknown;
        role.Named = true;
        value = attr.captured(2);
      }
    }
    if (!role.Named && role.Subject.isEmpty()) {
      // The grammatical head must be the actual projected column.
      // Bind by possessive, scoped subject or predicate, never by the
      // order of mentions or the expected value. Match whole sentences.
      static const QRegularExpression possessive(
          R"(\A(\S+?)(?:'s |’s |的)\s*(.+)\z)");
      static const QRegularExpression scoped(
          R"(\A(?:[Ff]or |当)(\S+?)(?: +|是|为|等于)(\S+?)(?:时)?[,，]\s*(.+)\z)");
      static const QRegularExpression inverted(
          R"(\A(\S+) is (?:the )?(\S+) for (\S+)\z)");
      const auto own = possessive.match(sentence);
      const auto scope = scoped.match(sentence);
      const auto reverse = inverted.match(sentence);
      if (scope.hasMatch() || own.hasMatch()) {
        if (scope.hasMatch() && inlineValue(scope.captured(1)) != Where)
          return unknown;
        // 时 can belong to a real key. Never discard it as a particle
        // when the unshortened spelling names a row as well.
        if (scope.hasMatch() && sentence.at(scope.capturedEnd(2)) == u'时' &&
            Graph.Outgoing.contains(scope.captured(2) + u'时'))
          return unknown;
        const auto attr =
            member(scope.hasMatch() ? scope.captured(3) : own.captured(2));
        if (!attr.hasMatch() || inlineValue(attr.captured(1)) != Column)
          return unknown;
        role = {
            inlineValue(scope.hasMatch() ? scope.captured(2) : own.captured(1)),
            true, true};
        value = attr.captured(2);
      } else if (reverse.hasMatch() &&
                 inlineValue(reverse.captured(2)) == Column) {
        role = {topicId(reverse.captured(3), Graph.Outgoing), true, true};
        value = reverse.captured(1);
      }
    }

    if (!stripStop(value, Alternatives))
      return unknown;
    value = inlineValue(value);
    if (!Alternatives.contains(value))
      return unknown;
    // A verified citation can supply the missing subject of a final
    // answer label or a single output slot. A separate supporting row
    // must not change the referent of an unlabelled value. An arrow,
    // key echo or detached field name is never a conclusion.
    if (!cited.isEmpty() && i + 1 == parts.size() && role.Subject.isEmpty() &&
        (labelled || (!otherRow && (parts.size() == 1 || role.Named))) &&
        value != Equal && value != Column && value != Where) {
      // The model's tag is not a second witness. For a disputed value
      // in both domains, keep the independent inverse-edge requirement
      // unless a complete public relation already established both roles.
      if (!anchored && value != Expected && Graph.Outgoing.contains(value) &&
          (Graph.Outgoing.value(value).Target != Equal ||
           (!labelled && !role.Named && text != value)))
        return unknown;
      anchored = true;
    } else if (role.Named || !role.Subject.isEmpty()) {
      // A named property attached to a key ("the field for K") binds
      // both roles in a one-key projection. Detached labels and bare
      // source/target pairs do not. Validate every supporting assertion.
      if (!role.Named || role.Subject.isEmpty())
        return unknown;
      const auto edge = Graph.Outgoing.value(role.Subject);
      if (!edge.Record)
        return unknown;
      if (role.Subject != Equal) {
        if (labelled || edge.Target != value)
          return unknown;
        otherRow = true;
        continue;
      }
      anchored = true;
    }
    // A bare echo may agree with a complete relation but cannot anchor
    // one. Two different wrong values must not corroborate each other.
    if (!asserted.isEmpty() && asserted != value)
      return unknown;
    asserted = value;
  }
  if (!anchored)
    return unknown;
  return {check(asserted), cited.isEmpty() ? "field_claim" : "cited_claim",
          parts.size()};
}

bool ReadCheck::listsSelection(QString value) const {
  if (value.endsWith(u'.') || value.endsWith(u'。'))
    value.chop(1);
  if (!value.endsWith(u']'))
    return false;
  const auto items =
      value.mid(1, value.size() - 2).replace(u'，', u',').split(u',');
  if (items.size() != Values.size())
    return false;
  QHash<int, qsizetype> remaining;
  for (int n : Values)
    ++remaining[n];
  for (const auto &item : items) {
    int n;
    if (!integer(item.trimmed(), n) || --remaining[n] < 0)
      return false;
  }
  return true;
}

QStringList ReadCheck::statements(const QString &text) {
  // Keep decimal points and dots within identifiers. Retain terminal
  // punctuation for compareValue's check of ambiguous identifier endings.
  static const QRegularExpression boundary(R"((?<=。)|(?<=\.)(?=\s)|[\n;；])");
  auto parts = text.split(boundary, Qt::SkipEmptyParts);
  parts.removeIf([](const QString &s) { return s.trimmed().isEmpty(); });
  for (auto &part : parts)
    part = part.trimmed();
  return parts;
}

// A discourse is a set of compatible claims about one projection, not a
// search for a sentence that looks like an answer. Consume every clause.
// Unrelated assertions can be evidence only if the table proves them.
ReadCheck::Comparison ReadCheck::discourse(const QString &text, QString *claim,
                                           bool *support, bool located) const {
  if (!claim && text == Expected)
    return {Verdict::Match, "literal", 1};
  const auto parts = statements(text);
  const auto count = std::max<qsizetype>(1, parts.size());
  const auto abstain = [count](const char *reason) -> Comparison {
    return {Verdict::Unknown, reason, count};
  };
  QString subject, asserted;
  bool otherRow = false, targetRow = false, context = false;
  Comparison decision = abstain("unresolved_reference");
  const bool lookup = Op == Operation::Lookup;
  const bool ranking = Op == Operation::Order || Op == Operation::Rank;
  // The existing two-line grammar consumes a complete calculation and
  // labelled result only if the two stated values agree. A full stop can
  // serve as the same boundary. Never accept the calculation on its own.
  if (parts.size() == 2 && Alternatives.isEmpty()) {
    bool labelled = false;
    const auto pair = parts.first().trimmed() + u'\n' + parts.last().trimmed();
    auto value = assertion(pair, labelled);
    if (labelled && !value.isEmpty()) {
      auto claim = compareValue(value, pair, true, false);
      claim.Clauses = count;
      if (claim.Status != Verdict::Unknown)
        claim.Form = "consensus";
      return claim;
    }
  }
  for (const auto &clause : parts) {
    bool labelled = false;
    auto value = assertion(clause, labelled);
    if (value.isEmpty())
      return abstain("unparsed");

    // An isolated field assignment introduces a topic only for the next
    // sentence. It cannot silently redirect a later, unqualified answer.
    if (lookup && !labelled) {
      const auto topic = member(value);
      if (topic.hasMatch() && inlineValue(topic.captured(1)) == Where) {
        const auto id = topicId(topic.captured(2), Graph.Outgoing);
        if (token(id)) {
          if (!subject.isEmpty() || !Graph.Outgoing.value(id).Record)
            return abstain("unresolved_reference");
          subject = id;
          context = true;
          continue;
        }
      }
    }
    Projection role;
    if (lookup || ranking || Op == Operation::Key) {
      if (!subject.isEmpty()) {
        if (value.startsWith("Its ", Qt::CaseInsensitive))
          value.remove(0, 4);
        else if (value.startsWith(u'其'))
          value.remove(0, 1);
      }
      if (lookup) {
        if (!outputFirst(value, Column, Where, Graph.Outgoing, role))
          value = projection(value, Column, Where, role);
      } else if (ranking) {
        value = projection(value, By, Column, role);
      } else {
        value = projection(value, Key, {}, role);
      }
      if (value.isEmpty())
        return abstain("unparsed");
      if (!subject.isEmpty()) {
        if (!role.Named || !role.Subject.isEmpty())
          return abstain("unresolved_reference");
        role.Subject.swap(subject);
        role.Typed = true;
      }
      if (Op == Operation::Key && !role.Subject.isEmpty() &&
          role.Subject != Key)
        return abstain("unresolved_reference");
      if (ranking && (role.Named || !role.Subject.isEmpty())) {
        // A score associated with an item isn't a claim about its rank.
        if (value.endsWith(u'.') || value.endsWith(u'。'))
          value.chop(1);
        if (labelled || role.Subject.isEmpty() ||
            !Graph.Outgoing.contains(role.Subject) ||
            Graph.Outgoing.value(role.Subject).Target != inlineValue(value))
          return abstain("unconfirmed_context");
        context = true;
        continue;
      }
    }

    // A list of selected integers may support a reduction. It is never
    // itself the answer. Check the entire multiset, including repetitions.
    if (!labelled && !Values.isEmpty() && value.startsWith(u'[')) {
      if (context || !listsSelection(value))
        return abstain("unconfirmed_context");
      context = true;
      continue;
    }

    const bool bound = role.Named || !role.Subject.isEmpty();
    auto claim = compareValue(value, clause, labelled, bound);
    if (claim.Status == Verdict::Unknown)
      return abstain(claim.Form);
    if (lookup) {
      // A bare arrow between two overlapping domains does not establish
      // which side is the source. Require the field roles in that case.
      // An address is not evidence of direction. In the locator study
      // even a single cross-domain endpoint needs both named roles.
      if ((located || GraphTrial) && (!role.Typed || !role.Named) &&
          (Alternatives.contains(role.Subject) ||
           Graph.Outgoing.contains(value)))
        return abstain("role_collision");
      if (!role.Typed &&
          (role.Subject.isEmpty() || Alternatives.contains(role.Subject)) &&
          Graph.Outgoing.contains(value))
        return abstain("role_collision");
      if (!role.Subject.isEmpty() && role.Subject != Equal) {
        if (labelled || Graph.Outgoing.value(role.Subject).Target != value)
          return abstain("unconfirmed_context");
        otherRow = context = true;
        continue;
      }
      if (otherRow && role.Subject.isEmpty())
        return abstain("unresolved_reference");
      otherRow = false;
      targetRow |= !role.Subject.isEmpty();
    }
    // Compare the normalized values, never just their verdicts. Two
    // distinct wrong answers would otherwise appear to agree.
    if (!asserted.isEmpty() && value != asserted)
      return abstain("multiple_values");
    asserted = value;
    decision = claim;
  }
  // Only the checks above can certify a complete supporting fact, never
  // a merely plausible assertion or an unresolved topic.
  if (support)
    *support = context && asserted.isEmpty() && subject.isEmpty();
  if (!subject.isEmpty() || asserted.isEmpty() ||
      (lookup && context && !targetRow))
    return abstain("unresolved_reference");
  if (claim) {
    // A detached field can refer to a different row in surrounding prose.
    if (lookup && !targetRow)
      return abstain("unresolved_reference");
    *claim = asserted;
  }
  decision.Clauses = count;
  if (count > 1)
    decision.Form = context ? "linked" : "consensus";
  return decision;
}

// The local proof establishes what a complete assertion would mean, not
// whether the author endorses it. Do not pay a reader to pick between
// competing values, to fill in missing data, or to solve a problem.
ReadCheck::Witness ReadCheck::witness(QStringList statements) const {
  Witness result;
  result.Clauses = std::move(statements);
  const auto &parts = result.Clauses;
  const bool lookup = Op == Operation::Lookup;
  QString residue;
  // Field names come from the query, not a list of answer cues. Two
  // explicit, delimited assignments can be embedded in prose. Do not
  // detach a bare identifier or infer direction from mention order.
  auto assignment = [](const QString &field) {
    return QRegularExpression(
        QStringLiteral(R"re((?<![\p{L}\p{N}_.-])%1\s*[:：=]\s*)re"
                       R"re(([\x60"“「][\p{L}\p{N}_.-]+[\x60"”」]))re")
            .arg(QRegularExpression::escape(field)));
  };
  const auto sourceField = lookup ? assignment(Where) : QRegularExpression{};
  const auto targetField = lookup ? assignment(Column) : QRegularExpression{};
  for (qsizetype i = 0; i < parts.size(); ++i) {
    auto statement = parts.at(i);
    if (lookup) {
      // Bind an adjacent topic and its property as one assertion. For
      // overlapping domains a typed edge can prove both roles; an
      // untyped or reversed arrow still cannot.
      const auto topic = member(statement);
      if (topic.hasMatch() && inlineValue(topic.captured(1)) == Where &&
          topicId(topic.captured(2), Graph.Outgoing) == Equal &&
          i + 1 < parts.size()) {
        statement += u'\n' + parts.at(++i);
      } else {
        normalizeEdge(statement, Where, Equal, Column);
      }
    }
    QString claim;
    auto check = discourse(statement, &claim);
    if (lookup && claim.isEmpty() && i + 1 < parts.size() &&
        statement == parts.at(i)) {
      const auto source = sourceField.match(statement);
      const auto target = targetField.match(parts.at(i + 1));
      if (source.hasMatch() && target.hasMatch() &&
          inlineValue(source.captured(1)) == Equal) {
        const auto field = inlineValue(target.captured(1));
        if (!token(field) || !Alternatives.contains(field))
          return {};
        residue +=
            statement.remove(source.capturedStart(), source.capturedLength()) +
            u'\n';
        auto next = parts.at(++i);
        residue +=
            next.remove(target.capturedStart(), target.capturedLength()) +
            u'\n';
        claim = field;
        check.Status = this->check(field);
      }
    }
    if (!claim.isEmpty()) {
      // No inferred operands, omitted list items or normalized guesses.
      if (!result.Label.isEmpty() || !parts.at(i).contains(claim))
        return {};
      result.Label = candidateLabel(i + 1, claim);
      result.Status = check.Status;
      continue;
    }
    // Unparsed text may be connective prose, never another number,
    // mapping, or member of either evidence domain. Check substrings
    // conservatively: a false overlap only forgoes the optional request.
    residue += statement + u'\n';
  }
  static const QRegularExpression fact(R"([\p{N}=→←]|->|<-)");
  if (result.Label.isEmpty() || residue.contains(fact))
    return {};
  for (const auto &value : Alternatives)
    if (residue.contains(value))
      return {};
  if (lookup)
    for (auto it = Graph.Outgoing.cbegin(); it != Graph.Outgoing.cend(); ++it)
      if (residue.contains(it.key()))
        return {};
  return result;
}

QString ReadCheck::candidateLabel(qsizetype line, const QString &value) const {
  auto label = QString::number(line) + u'|';
  if (Op == Operation::Lookup)
    label += Equal + u'|';
  return label + value;
}

// The private wire carries addresses only. Resolve whole clauses locally,
// then apply the same proof over the entire draft as for a quotation.
ReadCheck::Comparison
ReadCheck::verifyLocation(QStringList parts, const QString &selection) const {
  const auto count = parts.size();
  const auto reject = [count](const char *form) -> Comparison {
    return {Verdict::Unknown, form, count};
  };
  if (selection == "?")
    return reject("declined");
  static const QRegularExpression single(R"(\A(0|[1-9][0-9]*)\z)");
  static const QRegularExpression pair(
      R"(\A\[\s*(0|[1-9][0-9]*)\s*,\s*(0|[1-9][0-9]*)\s*\]\z)");
  const bool lookup = Op == Operation::Lookup;
  const auto ids = (lookup ? pair : single).match(selection);
  if (!ids.hasMatch())
    return reject("malformed");
  int source, target;
  if (!integer(ids.captured(1), source) ||
      !integer(ids.captured(lookup ? 2 : 1), target) || source < 1 ||
      source > count || target < 1 || target > count)
    return reject("out_of_range");

  const auto value = locatedValue(parts, source, target);
  if (value.isEmpty())
    return reject("unbound");
  return proveSelection(std::move(parts), target - 1, value);
}

QString ReadCheck::locatedValue(const QStringList &parts, qsizetype source,
                                qsizetype target) const {
  const auto index = target - 1;
  auto statement = parts.at(index);
  if (source != target) {
    // Only an immediately preceding, explicit topic can bind a property.
    // The second clause must actually use that topic, not assert a
    // self-contained relation after a spurious source reference.
    if (source != target - 1)
      return {};
    const auto &topic = parts.at(source - 1);
    const auto from = member(topic);
    if (!from.hasMatch() || inlineValue(from.captured(1)) != Where ||
        topicId(from.captured(2), Graph.Outgoing) != Equal)
      return {};
    statement = topic + u'\n' + statement;
  } else if (Op == Operation::Lookup) {
    normalizeEdge(statement, Where, Equal, Column);
  }
  QString value;
  const auto claim = discourse(statement, &value, nullptr, /*located=*/true);
  if (claim.Status == Verdict::Unknown || value.isEmpty() ||
      !parts.at(index).contains(value))
    return {};
  return value;
}

// Bind *only* explicit roles in the draft. A projection may list the
// fields in either order, independently of their physical file columns.
// Canonicalize a private copy for the existing whole-statement verifier;
// neither the user's answer nor the reader's fragments are rewritten.
bool ReadCheck::bindGraphRows(QStringList &parts) const {
  const auto &from = Graph.From.Name;
  const auto &to = Graph.To.Name;
  const auto bind = [&](QString &part, const QString &source,
                        const QString &target) {
    // A non-query row can only be support, never an alternative answer.
    // A contradiction needs a known target and the unique requested key.
    const auto edge = Graph.Outgoing.value(source);
    if (!edge.Record || !Alternatives.contains(target) ||
        (source != Equal && edge.Target != target))
      return false;
    part = to + "=\"" + target + "\", " + from + "=\"" + source + '"';
    return true;
  };

  const auto pair = [](const QString &line) {
    QJsonArray rows;
    if (!parseCsvRows(line, rows, 2) || rows.size() != 1)
      return QJsonArray{};
    return rows.first().toArray();
  };
  for (qsizetype i = 0; i < parts.size(); ++i) {
    auto &part = parts[i];
    const auto header = pair(part);
    const bool forward =
        !header.isEmpty() && header.at(0) == from && header.at(1) == to;
    if (forward ||
        (!header.isEmpty() && header.at(0) == to && header.at(1) == from)) {
      // An exact two-field header binds contiguous complete records only.
      // Never borrow a header from the tool to interpret a bare pair.
      const auto first = i;
      while (i + 1 < parts.size()) {
        const auto row = pair(parts.at(i + 1));
        if (row.isEmpty())
          break;
        if (!bind(parts[++i], row.at(forward ? 0 : 1).toString(),
                  row.at(forward ? 1 : 0).toString()))
          return false;
      }
      if (i == first)
        return false;
      part.clear(); // keep the original positions
      continue;
    }

    // Named pairs such as "field: A, property: B" are also projections.
    // Keep any unparsed surrounding prose for the normal residue check.
    static const QRegularExpression separator("[,，]");
    const auto split = part.indexOf(separator);
    if (split <= 0)
      continue;
    const auto left = member(part.left(split).trimmed());
    const auto right = member(part.mid(split + 1).trimmed());
    if (!left.hasMatch() || !right.hasMatch())
      continue;
    const auto a = inlineValue(left.captured(1));
    const auto b = inlineValue(right.captured(1));
    if (!((a == from && b == to) || (b == from && a == to)))
      continue;
    // Only the last assignment can carry sentence punctuation.
    const auto source = a == from ? inlineValue(left.captured(2))
                                  : topicId(right.captured(2), Graph.Outgoing);
    auto target = (a == to ? left : right).captured(2);
    if ((b == to && !stripStop(target, Alternatives)) ||
        !bind(part, source, inlineValue(target)))
      return false;
  }
  return true;
}

ReadCheck::Choices ReadCheck::choices(QStringList parts) const {
  if (graph() && !bindGraphRows(parts))
    return {{}, Verdict::Unknown, "unproved"};
  // These are all the legal address shapes of verifyLocation. Enumerate
  // both field orders within a statement and explicit topic/property
  // pairs, never a Cartesian product of mentions or rows from the file.
  Choices result;
  QString asserted;
  for (qsizetype target = 1; target <= parts.size(); ++target) {
    const bool adjacent = Op == Operation::Lookup && target > 1;
    for (auto source = adjacent ? target - 1 : target; source <= target;
         ++source) {
      const auto value = locatedValue(parts, source, target);
      if (value.isEmpty())
        continue;
      if (!asserted.isEmpty() && asserted != value)
        return {{}, Verdict::Unknown, "competing"};
      asserted = value;
      result.Entries.append(Choice{source, target, {}});
    }
  }
  if (result.Entries.isEmpty())
    return result;

  // A complete binding is neither a bare lookup echo nor supporting
  // context. Check the whole draft once, without protecting any fragment
  // selected by a reader. The same single-claim witness as verifyLocation
  // must authenticate each surviving address, including its literal value.
  const auto proof = selectionWitness(parts, -1, asserted);
  result.Entries.removeIf([&](const Choice &entry) {
    return proof.Status == Verdict::Unknown ||
           proof.Label != candidateLabel(entry.Target, asserted);
  });
  if (result.Entries.isEmpty())
    return {{}, Verdict::Unknown, "unproved"};
  for (qsizetype i = 0; i < result.Entries.size(); ++i)
    result.Entries[i].Id = "C" + QString::number(i + 1);
  result.Status = proof.Status;
  result.Reason = "ready";
  return result;
}

// A selection is an untrusted address, not an answer. It may identify a
// span worth checking but cannot make the surrounding evidence disappear.
ReadCheck::Comparison
ReadCheck::verifyCandidate(QStringList parts, const QString &selection) const {
  const auto count = parts.size();
  const auto reject = [count](const char *form) -> Comparison {
    return {Verdict::Unknown, form, count};
  };
  if (selection == "?")
    return reject("declined");
  const auto fields = selection.split(u'|');
  const bool lookup = Op == Operation::Lookup;
  int line;
  if (fields.size() != (lookup ? 3 : 2) || !integer(fields.first(), line) ||
      line < 1 || line > count || fields.last().isEmpty())
    return reject("malformed");
  if (lookup && fields.at(1) != Equal)
    return reject("wrong_source");
  const auto &value = fields.last();
  const auto index = line - 1;
  if (!parts.at(index).contains(value))
    return reject("unanchored");

  return proveSelection(std::move(parts), index, value);
}

ReadCheck::Witness ReadCheck::selectionWitness(QStringList parts,
                                               qsizetype index,
                                               const QString &value) const {
  const auto count = parts.size();
  // Preserve clause positions and adjacency. A repeated bare identifier
  // can corroborate a directed statement, never supply either role. A
  // different identifier, an unverified list, or an unsupported score
  // must still block the proof. Never discard a competing assertion.
  for (qsizetype i = 0; i < count; ++i) {
    if (i == index)
      continue;
    auto &part = parts[i];
    if (Op == Operation::Lookup && token(value) &&
        (part == value || part == value + u'。' ||
         (part == value + u'.' && !Alternatives.contains(part) &&
          !Graph.Outgoing.contains(part)))) {
      part.clear();
      continue;
    }
    bool support = false;
    discourse(part, nullptr, &support);
    if (support)
      part.clear();
  }

  // Reparse whole assertions, including both named fields in overlapping
  // domains. A substring hit alone (e.g. 61 inside -61) proves nothing.
  return witness(std::move(parts));
}

ReadCheck::Comparison ReadCheck::proveSelection(QStringList parts,
                                                qsizetype index,
                                                const QString &value) const {
  const auto count = parts.size();
  const auto proof = selectionWitness(std::move(parts), index, value);
  if (proof.Label != candidateLabel(index + 1, value) ||
      proof.Status == Verdict::Unknown)
    return {Verdict::Unknown, "unproved", count};
  return {proof.Status, "verified", count};
}
} // namespace neverd::harness
