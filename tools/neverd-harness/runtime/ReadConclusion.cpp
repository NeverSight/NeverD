//===- ReadConclusion.cpp - Compare ordinary replies to file facts --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognize a complete assertion about the requested value. Never pick a
/// substring because it happens to agree with the result of a computation.
//===----------------------------------------------------------------------===//
#include "ReadCheck.h"

#include <QRegularExpression>
#include <QStringList>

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

// For a directed lookup accept a named field, a key -> value statement,
// or a statement that names both sides. Preserve the spelling and direction
// of every supplied field and key. Never accept the value of a different row.
QString projection(QString text, const QString &field, const QString &key,
                   const QString &identity, bool &bound) {
  static const QRegularExpression row(
      R"(\A(?:[Ff]or |当)?(\S+?)\s*(?:=|等于|为)\s*(\S+?)(?:时)?[,，]\s*(.+)\z)");
  static const QRegularExpression member(
      R"(\A(?:[Tt]he )?(\S+?)(?: is +| equals +|\s*(?:为|是|=|[:：])\s*)(.+)\z)");
  static const QRegularExpression keyed(
      R"(\A(?:[Tt]he )?(\S+) (?:for|corresponding to) (\S+) is +(.+)\z)");
  static const QRegularExpression keyedZh(
      R"(\A(\S+?)\s*对应的\s*(\S+?)\s*(?:是|为|[:：])\s*(.+)\z)");
  static const QRegularExpression arrow(
      R"(\A(\S+?)(?: maps to | corresponds to |\s*(?:->|→|对应|映射到)\s*)(.+)\z)");
  const auto source = row.match(text);
  if (source.hasMatch()) {
    if (key.isEmpty() || inlineValue(source.captured(1)) != key ||
        inlineValue(source.captured(2)) != identity)
      return {};
    text = source.captured(3);
  }
  const auto keyedValue = keyed.match(text);
  const auto chinese = keyedZh.match(text);
  if (keyedValue.hasMatch() || chinese.hasMatch()) {
    if (source.hasMatch() ||
        inlineValue(keyedValue.captured(1) + chinese.captured(2)) != field ||
        inlineValue(keyedValue.captured(2) + chinese.captured(1)) != identity)
      return {};
    bound = true;
    return keyedValue.captured(3) + chinese.captured(3);
  }
  const auto named = member.match(text);
  if (named.hasMatch()) {
    if (inlineValue(named.captured(1)) != field)
      return {};
    bound = true;
    return named.captured(2);
  }
  if (source.hasMatch())
    return {};
  const auto pair = arrow.match(text);
  if (pair.hasMatch()) {
    if (inlineValue(pair.captured(1)) != identity)
      return {};
    bound = true;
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

ReadCheck::Comparison ReadCheck::conclusion(const QString &answer) const {
  if (!ready())
    return {Verdict::Unknown, "unresolved"};
  const auto original = answer.trimmed();
  if (original == Expected)
    return {Verdict::Match, "literal"};

  bool labelled = false, bound = false;
  auto value = assertion(original, labelled);
  if (Op == Operation::Lookup)
    value = projection(value, Column, Where, Equal, bound);
  else if (Op == Operation::Key)
    value = projection(value, Key, {}, Key, bound);
  if (value.isEmpty())
    return {Verdict::Unknown, "ambiguous"};

  if (value.endsWith(u'.') || value.endsWith(u'。')) {
    const auto stem = value.chopped(1);
    // Both "id" and "id." can be real labels in the same file.
    if (Alternatives.contains(value) && Alternatives.contains(stem))
      return {Verdict::Unknown, "ambiguous"};
    if (!Alternatives.contains(value))
      value = stem;
  }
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
} // namespace neverd::harness
