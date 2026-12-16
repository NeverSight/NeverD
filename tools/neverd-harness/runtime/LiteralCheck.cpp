//===- LiteralCheck.cpp - Copy check for script literals ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find script literals that are near copies of recorded data. A model that
/// retypes a table or a constant sometimes changes one byte of it, and the
/// script then computes a plausible but wrong result.
///
//===----------------------------------------------------------------------===//
#include "LiteralCheck.h"

#include "Config.h"

#include <QByteArray>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace neverd::harness {
namespace {
// An integer of four or eight bytes as some text wrote it.
struct Integer {
  quint64 Number = 0;
  int Width = 0;
  QString Shown;
  QString Label;
};

// Bytes in memory order, with the places of every three-byte sequence.
struct Run {
  QByteArray Bytes;
  QString Label;
  QHash<quint32, QList<qsizetype>> Anchors;
};

struct Corpus {
  QList<Integer> Integers;
  QList<Run> Runs;
  // Every recorded value a typed one can equal, most significant byte
  // first: integers as written, and each window of a run.
  std::vector<quint64> Wide;
  std::vector<quint32> Narrow;
  bool HasAddresses = false;
  quint64 Low = 0, High = 0;

  bool has(quint64 number, int width) const {
    return width == 8 ? std::binary_search(Wide.cbegin(), Wide.cend(), number)
                      : std::binary_search(Narrow.cbegin(), Narrow.cend(),
                                           static_cast<quint32>(number));
  }
};

quint64 pack(QByteArrayView bytes) {
  quint64 number = 0;
  for (const auto byte : bytes)
    number = number << 8 | static_cast<uchar>(byte);
  return number;
}

QByteArray unpack(quint64 number, int width) {
  QByteArray bytes(width, '\0');
  for (int i = width - 1; i >= 0; --i, number >>= 8)
    bytes[i] = static_cast<char>(number & 0xff);
  return bytes;
}

quint64 reversed(quint64 number, int width) {
  return width == 8 ? qbswap(number) : qbswap(static_cast<quint32>(number));
}

// Data that could be told apart from padding, a mask or a counter.
bool varied(QByteArrayView bytes) {
  std::array<bool, 256> seen{};
  qsizetype distinct = 0;
  for (const auto byte : bytes)
    if (!std::exchange(seen[static_cast<uchar>(byte)], true))
      ++distinct;
  return distinct >=
         std::max<qsizetype>(kLiteralMinDistinctBytes, bytes.size() / 2);
}

bool oneByteApart(quint64 left, quint64 right) {
  auto difference = left ^ right;
  int bytes = 0;
  for (; difference; difference >>= 8)
    if (difference & 0xff)
      ++bytes;
  return bytes == 1;
}

QString spaced(QByteArrayView bytes) {
  return QString::fromLatin1(bytes.toByteArray().toHex(' '));
}

QString hexadecimal(quint64 number) {
  return "0x" + QString::number(number, 16);
}

// The digits of a hexadecimal literal wide enough to be data, else no width.
Integer integerOf(QStringView digits) {
  QString compact;
  for (const auto ch : digits)
    if (ch != '_')
      compact.append(ch);
  qsizetype zeros = 0;
  while (zeros + 1 < compact.size() && compact[zeros] == '0')
    ++zeros;
  compact.remove(0, zeros);
  if (compact.size() < kLiteralMinHexDigits || compact.size() > 16)
    return {};
  return {
      compact.toULongLong(nullptr, 16), compact.size() <= 8 ? 4 : 8, {}, {}};
}

const QRegularExpression &integerPattern() {
  static const QRegularExpression pattern(
      R"((?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f_]+))");
  return pattern;
}

Corpus readRecords(const QList<LiteralRecord> &records) {
  static const QRegularExpression run(
      R"((?<![0-9A-Za-z_])[0-9A-Fa-f]{16,}(?![0-9A-Za-z_]))");
  // Tools quote the addresses of their headers and rows, and a listing line
  // starts with its own.
  static const QRegularExpression address(
      R"re("0[xX]([0-9A-Fa-f]{1,16})"|^0[xX]([0-9A-Fa-f]{1,16})\s)re",
      QRegularExpression::MultilineOption);
  Corpus corpus;
  qsizetype budget = kLiteralRecordCharacters;
  quint64 low = ~quint64{0}, high = 0;
  QSet<std::pair<quint64, int>> seen;
  for (const auto &record : records) {
    if (budget <= 0)
      break;
    const auto text = QStringView(record.Text).left(budget);
    budget -= text.size();
    for (auto it = address.globalMatchView(text); it.hasNext();) {
      const auto match = it.next();
      const auto digits =
          match.hasCaptured(1) ? match.capturedView(1) : match.capturedView(2);
      const auto value = digits.toULongLong(nullptr, 16);
      low = std::min(low, value);
      high = std::max(high, value);
      corpus.HasAddresses = true;
    }
    for (auto it = integerPattern().globalMatchView(text); it.hasNext();) {
      const auto match = it.next();
      auto integer = integerOf(match.capturedView(1));
      // A constant printed in several records is one value to compare with.
      if (!integer.Width || seen.contains({integer.Number, integer.Width}))
        continue;
      seen.insert({integer.Number, integer.Width});
      integer.Shown = match.captured(0);
      integer.Label = record.Label;
      corpus.Integers.append(integer);
    }
    for (auto it = run.globalMatchView(text); it.hasNext();) {
      const auto digits = it.next().capturedView(0);
      if (digits.size() % 2)
        continue;
      Run recorded{QByteArray::fromHex(digits.toLatin1()), record.Label, {}};
      const auto &bytes = recorded.Bytes;
      for (qsizetype at = 0; at + 3 <= bytes.size(); ++at)
        recorded
            .Anchors[static_cast<quint32>(
                pack(QByteArrayView(bytes).sliced(at, 3)))]
            .append(at);
      corpus.Runs.append(std::move(recorded));
    }
  }
  if (corpus.HasAddresses) {
    corpus.Low = low > kLiteralAddressSlack ? low - kLiteralAddressSlack : 0;
    corpus.High = high < ~quint64{0} - kLiteralAddressSlack
                      ? high + kLiteralAddressSlack
                      : ~quint64{0};
  }
  for (const auto &integer : corpus.Integers) {
    if (integer.Width == 8)
      corpus.Wide.push_back(integer.Number);
    else
      corpus.Narrow.push_back(static_cast<quint32>(integer.Number));
  }
  for (const auto &recorded : corpus.Runs) {
    const QByteArrayView bytes(recorded.Bytes);
    for (qsizetype at = 0; at + 8 <= bytes.size(); ++at)
      corpus.Wide.push_back(pack(bytes.sliced(at, 8)));
    // An array of words starts where its read starts.
    for (qsizetype at = 0; at + 4 <= bytes.size(); at += 4)
      corpus.Narrow.push_back(static_cast<quint32>(pack(bytes.sliced(at, 4))));
  }
  std::sort(corpus.Wide.begin(), corpus.Wide.end());
  std::sort(corpus.Narrow.begin(), corpus.Narrow.end());
  return corpus;
}

int hexDigit(QChar ch) {
  const auto c = ch.unicode();
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// The bytes of a quoted literal's body with its escapes applied, or nothing
// for text outside Latin-1.
QByteArray unescaped(QStringView body) {
  QByteArray bytes;
  for (qsizetype i = 0; i < body.size(); ++i) {
    auto ch = body[i].unicode();
    if (ch == '\\' && i + 1 < body.size()) {
      ch = body[++i].unicode();
      const int high = i + 2 < body.size() ? hexDigit(body[i + 1]) : -1;
      const int low = high < 0 ? -1 : hexDigit(body[i + 2]);
      if (ch == 'x' && low >= 0) {
        bytes.append(static_cast<char>(high * 16 + low));
        i += 2;
        continue;
      }
      if (ch == 'n')
        ch = '\n';
      else if (ch == 'r')
        ch = '\r';
      else if (ch == 't')
        ch = '\t';
      else if (ch == '0')
        ch = '\0';
    }
    if (ch > 0xff)
      return {};
    bytes.append(static_cast<char>(ch));
  }
  return bytes;
}

struct Script {
  QList<Integer> Integers;
  QList<QByteArray> Runs;
};

// Instruction decoders and flag tests select bit fields, as in
// `(word & 0x0ffffff0) == 0x012fff30`. The mask and the pattern it selects
// share most bytes with the words they decode, yet neither is a copy of one.
// A mask is an operand of a single `&`; a pattern is compared with a field
// such a mask selects, has zeros wherever the mask does, and the mask clears
// some bit of its width. Truncation to a width, `(h & 0xffffffff) ==
// 0x...`, selects no field, so the value it compares is still checked.
bool fieldMaskOrPattern(QStringView text, qsizetype start, qsizetype end,
                        const Integer &typed) {
  auto before = start;
  while (before > 0 && (text[before - 1].isSpace() || text[before - 1] == '('))
    --before;
  if (before > 0 && text[before - 1] == '&' &&
      (before < 2 || text[before - 2] != '&'))
    return true;
  auto after = end;
  while (after < text.size() && (text[after].isSpace() || text[after] == ')'))
    ++after;
  if (after < text.size() && text[after] == '&' &&
      (after + 1 == text.size() || text[after + 1] != '&'))
    return true;

  static const QRegularExpression maskBefore(
      R"((?<!&)&\s*0[xX]([0-9A-Fa-f_]+)\s*\)?\s*[=!]=\s*$)");
  static const QRegularExpression maskAfter(
      R"(^\s*[=!]=\s*\(?[^()&\n]*(?<!&)&\s*0[xX]([0-9A-Fa-f_]+))");
  const auto lineStart = text.first(start).lastIndexOf(u'\n') + 1;
  auto lineEnd = text.indexOf(u'\n', end);
  if (lineEnd < 0)
    lineEnd = text.size();
  auto found = maskBefore.matchView(text.sliced(lineStart, start - lineStart));
  if (!found.hasMatch())
    found = maskAfter.matchView(text.sliced(end, lineEnd - end));
  if (!found.hasMatch())
    return false;
  QString digits = found.captured(1);
  digits.remove(u'_');
  if (digits.size() > 16)
    return false;
  bool ok = false;
  const auto mask = digits.toULongLong(&ok, 16);
  const quint64 full = typed.Width == 8 ? ~quint64{0} : quint64{0xffffffff};
  return ok && (mask & full) != full && (typed.Number & ~mask & full) == 0;
}

Script readScript(const QString &code) {
  static const QRegularExpression quoted(
      R"re([bBrRuU]{0,2}("""[\s\S]*?"""|'''[\s\S]*?'''|"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'))re");
  static const QRegularExpression blank(R"(\s+)");
  static const QRegularExpression digits(R"(\A(?:[0-9A-Fa-f]{2})+\z)");
  // Small numbers in a row: a table written out byte by byte.
  static const QRegularExpression list(
      R"re((?<![0-9A-Za-z_.])(?:(?:0[xX][0-9A-Fa-f]{1,2}|[0-9]{1,3})\s*,\s*)+(?:0[xX][0-9A-Fa-f]{1,2}|[0-9]{1,3})(?![0-9A-Za-z_.]))re");
  static const QRegularExpression separator(R"(\s*,\s*)");
  Script script;
  qsizetype budget = kLiteralScriptBytes;
  const auto keep = [&](QByteArray bytes) {
    if (bytes.size() < kLiteralMinRunBytes || bytes.size() > budget)
      return;
    budget -= bytes.size();
    script.Runs.append(std::move(bytes));
  };
  QString plain;
  qsizetype copied = 0;
  for (auto it = quoted.globalMatch(code); it.hasNext();) {
    const auto match = it.next();
    plain += QStringView(code).sliced(copied, match.capturedStart() - copied);
    plain += "\"\"";
    copied = match.capturedEnd();
    const auto whole = match.capturedView(1);
    const auto marks =
        whole.startsWith(u"\"\"\"") || whole.startsWith(u"'''") ? 3 : 1;
    const auto body = whole.sliced(marks, whole.size() - 2 * marks);
    const auto compact = body.toString().remove(blank);
    if (digits.matchView(compact).hasMatch())
      keep(QByteArray::fromHex(compact.toLatin1()));
    else if (body.contains(u"\\x"))
      keep(unescaped(body));
  }
  plain += QStringView(code).sliced(copied);
  for (auto it = list.globalMatch(plain); it.hasNext();) {
    QByteArray bytes;
    bool small = true;
    for (const auto &item : it.next().captured(0).split(separator)) {
      const auto value = item.toUInt(nullptr, 0);
      small = small && value <= 0xff;
      bytes.append(static_cast<char>(value));
    }
    if (small)
      keep(std::move(bytes));
  }
  for (auto it = integerPattern().globalMatch(plain);
       it.hasNext() && script.Integers.size() < kLiteralScriptIntegers;) {
    const auto match = it.next();
    auto integer = integerOf(match.capturedView(1));
    if (!integer.Width || fieldMaskOrPattern(plain, match.capturedStart(),
                                             match.capturedEnd(), integer))
      continue;
    integer.Shown = match.captured(0);
    script.Integers.append(integer);
  }
  return script;
}

class Finder {
public:
  explicit Finder(const Corpus &corpus) : Records(corpus) {}

  void integer(const Integer &typed) {
    const auto other = reversed(typed.Number, typed.Width);
    // An address has neighbours that are no copies of it.
    if (Records.HasAddresses && typed.Number >= Records.Low &&
        typed.Number <= Records.High)
      return;
    if (!varied(unpack(typed.Number, typed.Width)) ||
        Records.has(typed.Number, typed.Width) ||
        Records.has(other, typed.Width))
      return;
    for (const auto &recorded : Records.Integers)
      if (recorded.Width == typed.Width &&
          oneByteApart(typed.Number, recorded.Number))
        report(typed.Shown, recorded.Shown, recorded.Label, {});
    for (const auto &recorded : Records.Runs) {
      const QByteArrayView bytes(recorded.Bytes);
      const qsizetype step = typed.Width == 8 ? 1 : typed.Width;
      for (qsizetype at = 0; at + typed.Width <= bytes.size(); at += step) {
        const auto window = bytes.sliced(at, typed.Width);
        const auto number = pack(window);
        const bool same = oneByteApart(typed.Number, number);
        if ((same || oneByteApart(other, number)) && varied(window))
          report(typed.Shown,
                 hexadecimal(same ? number : reversed(number, typed.Width)),
                 recorded.Label, spaced(window));
      }
    }
  }

  void run(const QByteArray &typed) {
    const QByteArrayView bytes(typed);
    // Against a whole recorded integer, stored in either byte order.
    for (const auto &recorded : Records.Integers) {
      if (recorded.Width != 8 || !varied(unpack(recorded.Number, 8)))
        continue;
      const auto other = qbswap(recorded.Number);
      for (qsizetype at = 0; at + 8 <= bytes.size(); ++at) {
        const auto number = pack(bytes.sliced(at, 8));
        const bool same = oneByteApart(number, recorded.Number);
        if ((same || oneByteApart(number, other)) && !Records.has(number, 8))
          report(spaced(bytes.sliced(at, 8)),
                 spaced(unpack(same ? recorded.Number : other, 8)),
                 recorded.Label, recorded.Shown);
      }
    }
    // Against a recorded run: one byte differs, and bytes on both sides of
    // it agree at the same alignment. Where two reads overlap, a run joined
    // from both agrees on one side only.
    const qsizetype side = kLiteralSideBytes;
    for (const auto &recorded : Records.Runs) {
      const QByteArrayView data(recorded.Bytes);
      for (qsizetype at = side; at + side < bytes.size(); ++at) {
        const auto anchors = recorded.Anchors.constFind(
            static_cast<quint32>(pack(bytes.sliced(at - side, side))));
        if (anchors == recorded.Anchors.cend())
          continue;
        const auto places =
            std::min<qsizetype>(anchors->size(), kLiteralAnchorPlaces);
        for (qsizetype place = 0; place < places; ++place) {
          const auto anchor = anchors->at(place);
          const auto there = anchor + side;
          if (there + side >= data.size() || data[there] == bytes[at] ||
              data.sliced(there + 1, side) != bytes.sliced(at + 1, side))
            continue;
          qsizetype left = side, right = side;
          while (at - left > 0 && there - left > 0 &&
                 bytes[at - left - 1] == data[there - left - 1])
            ++left;
          while (at + right + 1 < bytes.size() &&
                 there + right + 1 < data.size() &&
                 bytes[at + right + 1] == data[there + right + 1])
            ++right;
          if (left + right < kLiteralMatchBytes)
            continue;
          left = std::min<qsizetype>(left, kLiteralShownSideBytes);
          right = std::min<qsizetype>(right, kLiteralShownSideBytes);
          const auto shown = bytes.sliced(at - left, left + 1 + right);
          // The same bytes read elsewhere are a copy of that place.
          if (!varied(shown) ||
              std::any_of(Records.Runs.cbegin(), Records.Runs.cend(),
                          [&](const Run &other) {
                            return other.Bytes.contains(shown);
                          }))
            continue;
          report(spaced(shown),
                 spaced(data.sliced(there - left, left + 1 + right)),
                 recorded.Label, {});
        }
      }
    }
  }

  QList<LiteralSlip> Slips;

private:
  void report(const QString &typed, const QString &expected,
              const QString &label, const QString &recorded) {
    if (std::any_of(Slips.cbegin(), Slips.cend(), [&](const LiteralSlip &slip) {
          return slip.Typed == typed && slip.Expected == expected;
        }))
      return;
    Slips.append({typed, expected, label, recorded});
  }

  const Corpus &Records;
};
} // namespace

QString LiteralSlip::describe() const {
  auto text = Typed + " here, " + Expected + " in " + Label;
  if (!Recorded.isEmpty())
    text += " (" + Recorded + ")";
  return text;
}

QList<LiteralSlip> miscopiedLiterals(const QString &code,
                                     const QList<LiteralRecord> &records) {
  const auto script = readScript(code);
  if (script.Integers.isEmpty() && script.Runs.isEmpty())
    return {};
  const auto corpus = readRecords(records);
  Finder finder(corpus);
  for (const auto &typed : script.Integers)
    finder.integer(typed);
  for (const auto &typed : script.Runs)
    finder.run(typed);
  return finder.Slips;
}
} // namespace neverd::harness
