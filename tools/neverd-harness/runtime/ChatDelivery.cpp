//===- ChatDelivery.cpp - Declared chat output checks ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ChatDelivery.h"

#include "AnswerSchema.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <limits>
#include <set>

namespace neverd::harness {
namespace {
// Never silently validate just the last of two conflicting declarations.
using Json = nlohmann::json;
Json parseUnique(QStringView text) {
  QList<std::set<std::string>> objects;
  const auto bytes = text.toUtf8();
  return Json::parse(bytes.begin(), bytes.end(),
                     [&](int, Json::parse_event_t event, Json &value) {
                       if (event == Json::parse_event_t::object_start)
                         objects.emplaceBack();
                       else if (event == Json::parse_event_t::object_end)
                         objects.removeLast();
                       else if (event == Json::parse_event_t::key) {
                         const auto &key = value.get_ref<const std::string &>();
                         if (!objects.last().insert(key).second)
                           throw std::invalid_argument("duplicate key");
                       }
                       return true;
                     });
}

int integer(const Json &v) {
  if (!v.is_number_integer() || v < std::numeric_limits<int>::min() ||
      v > std::numeric_limits<int>::max())
    throw std::invalid_argument("integer expected");
  return v.get<int>();
}

QString string(const Json &v) {
  return QString::fromStdString(v.get<std::string>());
}

// RFC-style headerless records. Keep cell contents verbatim, including
// doubled quotes and embedded line breaks. Never pad or discard a column.
bool csv(QStringView text, int width, QJsonArray &rows) {
  QJsonArray row;
  QString cell;
  bool quoted = false, closed = false;
  for (qsizetype i = 0; i < text.size(); ++i) {
    const auto c = text[i];
    if (quoted) {
      if (c != u'"')
        cell += c;
      else if (i + 1 < text.size() && text[i + 1] == u'"') {
        cell += c;
        ++i;
      } else {
        quoted = false;
        closed = true;
      }
    } else if (c == u',' || c == u'\n' || c == u'\r') {
      row.append(cell);
      cell.clear();
      closed = false;
      if (c == u',')
        continue;
      if (c == u'\r' && (++i == text.size() || text[i] != u'\n'))
        return false;
      if (row.size() != width)
        return false;
      rows.append(row);
      row = {};
    } else if (closed || (c == u'"' && !cell.isEmpty()))
      return false;
    else if (c == u'"')
      quoted = true;
    else
      cell += c;
  }
  if (quoted)
    return false;
  if (!text.endsWith(u'\n')) {
    row.append(cell);
    if (row.size() != width)
      return false;
    rows.append(row);
  }
  return !rows.isEmpty();
}
} // namespace

std::optional<ChatDelivery> ChatDelivery::parse(QStringView prompt) {
  ChatDelivery result;
  constexpr QStringView opening = u"```neverd-output";
  if (!prompt.startsWith(opening))
    return result;
  prompt = prompt.sliced(opening.size());
  const auto close = prompt.indexOf(u"\n```");
  if ((!prompt.startsWith(u'\n') && !prompt.startsWith(u"\r\n")) || close < 0 ||
      prompt.sliced(close + 4).trimmed().isEmpty() ||
      (!prompt.sliced(close + 4).startsWith(u'\n') &&
       !prompt.sliced(close + 4).startsWith(u"\r\n")))
    return {};
  try {
    auto spec = parseUnique(prompt.first(close));
    const auto format = spec.at("format");
    spec.erase("format");
    if (format == "json")
      result.Format = Kind::Json;
    else if (format == "csv") {
      result.Format = Kind::Csv;
      result.Columns = integer(spec.at("columns"));
      spec.erase("columns");
      if (result.Columns < 1)
        return {};
      if (spec.contains("column")) {
        result.Column = integer(spec.at("column"));
        if (!spec.contains("range") || result.Column < 0 ||
            result.Column >= result.Columns)
          return {};
        spec.erase("column");
      }
    } else if (format == "fields") {
      result.Format = Kind::Fields;
      result.Separator = string(spec.at("separator"));
      if (result.Separator.isEmpty())
        return {};
      spec.erase("separator");
      if (spec.contains("ending")) {
        result.Ending = string(spec.at("ending"));
        if (result.Ending.isEmpty() || result.Ending.contains(result.Separator))
          return {};
        spec.erase("ending");
      }
    } else
      return {};
    if (spec.contains("range")) {
      const auto &r = spec.at("range");
      Range seq{integer(r.at("from")), integer(r.at("to")), {}};
      const auto low = qMin(seq.First, seq.Last),
                 high = qMax(seq.First, seq.Last);
      if (r.size() != 2 + r.count("omit"))
        return {};
      if (r.contains("omit")) {
        if (!r.at("omit").is_array())
          return {};
        for (const auto &v : r.at("omit")) {
          const auto n = integer(v);
          if (n < low || n > high || seq.Omit.contains(n))
            return {};
          seq.Omit.insert(n);
        }
        if (seq.Omit.size() == qint64(high) - low + 1)
          return {};
      }
      result.Sequence = std::move(seq);
      spec.erase("range");
    }
    if (spec.contains("schema")) {
      const auto &schema = spec.at("schema");
      if (!schema.is_object() || schema.empty())
        return {};
      result.Schema = std::make_shared<AnswerSchema>(schema);
      spec.erase("schema");
    }
    if (!spec.empty() || !(result.Schema || result.Sequence || result.Columns))
      return {};
    return result;
  } catch (const std::exception &) {
    return {};
  }
}

bool ChatDelivery::accepts(const QString &text) const {
  QJsonArray values;
  if (Format == Kind::Json) {
    try {
      const auto doc = parseUnique(text);
      if (Schema && !Schema->validate(text).isEmpty())
        return false;
      if (!Sequence)
        return true;
      if (!doc.is_array())
        return false;
      for (const auto &item : doc)
        values.append(QString::number(integer(item)));
    } catch (const std::exception &) {
      return false;
    }
  } else {
    if (Format == Kind::Csv) {
      if (!csv(text, Columns, values))
        return false;
    } else {
      auto fields = text.split(Separator);
      if (!Ending.isEmpty() && fields.takeLast() != Ending)
        return false;
      values = QJsonArray::fromStringList(fields);
    }
    if (Schema &&
        !Schema
             ->validate(QString::fromUtf8(
                 QJsonDocument(values).toJson(QJsonDocument::Compact)))
             .isEmpty())
      return false;
  }
  if (!Sequence)
    return true;
  // Walk observed fields, not the declared range. Even an enormous interval
  // with a short answer takes time proportional to the input and omissions.
  const auto &seq = *Sequence;
  const qint64 step = seq.First <= seq.Last ? 1 : -1;
  const qint64 stop = seq.Last + step;
  qint64 next = seq.First;
  const auto advance = [&] {
    while (next != stop && seq.Omit.contains(static_cast<int>(next)))
      next += step;
  };
  advance();
  for (const auto &v : values) {
    const auto value = Format == Kind::Csv ? v.toArray().at(Column) : v;
    if (next == stop || value.toString() != QString::number(next))
      return false;
    next += step;
    advance();
  }
  return next == stop;
}
} // namespace neverd::harness
