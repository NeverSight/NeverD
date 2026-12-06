//===- IRHelpText.cpp - The IR reference as text --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One pass over the reply writes the rich text and the plain text together,
/// so the document and what Copy puts on the clipboard cannot drift apart.
//===----------------------------------------------------------------------===//

#include "IRHelpText.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QLocale>
#include <QRegularExpression>
#include <QStringList>

namespace neverd::gui {
namespace {

QString field(const QJsonObject &object, const char *key) {
  return object.value(QLatin1String(key)).toString();
}

QStringList strings(const QJsonValue &value) {
  QStringList result;
  for (const auto &item : value.toArray())
    if (item.isString())
      result << item.toString();
  return result;
}

/// Machine state as `name=value, ...`, in the order the example gives it.
QString stateLine(const QJsonValue &pairs) {
  QStringList parts;
  for (const auto &item : pairs.toArray()) {
    const auto pair = item.toArray();
    if (pair.size() == 2 && pair[0].isString() && pair[1].isString())
      parts << pair[0].toString() + QLatin1Char('=') + pair[1].toString();
  }
  return parts.join(QStringLiteral(", "));
}

/// An operand of an entry: what the formula calls it, what it is, and whether
/// the operation takes any number of them.
struct Input {
  QString name, text;
  bool variadic = false;
};

QList<Input> inputsOf(const QJsonObject &entry) {
  QList<Input> result;
  for (const auto &item : entry.value(QLatin1String("inputs")).toArray()) {
    const auto input = item.toObject();
    result.append({field(input, "name"), field(input, "text"),
                   input.value(QLatin1String("variadic")).toBool()});
  }
  return result;
}

/// What each name in an entry's formula stands for, for one row.
struct Binding {
  QString output;
  QList<std::pair<QString, QString>> inputs;
  /// The name and value of each, as `name=size`, for the sizes line.
  QStringList sizes;
};

/// The row's operands under the names the entry gives its inputs, or none when
/// the row does not fit the entry: fewer operands than the operation reads,
/// or more than it can.
std::optional<Binding> bind(const QList<Input> &inputs, const IRHelpRow &row) {
  qsizetype fixed = 0;
  for (const auto &input : inputs)
    if (!input.variadic)
      ++fixed;
  const bool variadic = fixed < inputs.size();
  if (row.inputs.size() < fixed || (!variadic && row.inputs.size() != fixed))
    return std::nullopt;
  Binding binding;
  binding.output = row.output;
  // The sizes are shown when the source gave one for every operand. An
  // operation with no output has no size for it (the first one is then 0).
  bool sized = row.sizes.size() == 1 + row.inputs.size();
  if (sized && !row.output.isEmpty() && row.sizes.first() <= 0)
    sized = false;
  for (qsizetype index = 0; sized && index < row.inputs.size(); ++index)
    sized = row.sizes.at(1 + index) > 0;
  if (sized && !row.output.isEmpty())
    binding.sizes << QStringLiteral("out=%1").arg(row.sizes.first());
  qsizetype next = 0;
  for (const auto &input : inputs) {
    if (!input.variadic) {
      binding.inputs.append({input.name, row.inputs.at(next)});
      if (sized)
        binding.sizes << QStringLiteral("%1=%2")
                             .arg(input.name)
                             .arg(row.sizes.at(1 + next));
      ++next;
      continue;
    }
    // The last input takes every operand left.
    QStringList values, sizes;
    for (qsizetype index = next; index < row.inputs.size(); ++index) {
      values << row.inputs.at(index);
      if (sized)
        sizes << QString::number(row.sizes.at(1 + index));
    }
    binding.inputs.append({input.name, values.join(QStringLiteral(", "))});
    if (sized && !sizes.isEmpty())
      binding.sizes << QStringLiteral("%1=%2").arg(
          input.name, sizes.join(QLatin1Char('/')));
    next = row.inputs.size();
  }
  return binding;
}

/// \p formula with each `{name}` it holds replaced by what the row has there,
/// or none if the formula writes an output the row has not.
std::optional<QString> instantiate(const QString &formula,
                                   const Binding &binding) {
  QString result;
  qsizetype at = 0;
  while (at < formula.size()) {
    const auto open = formula.indexOf(QLatin1Char('{'), at);
    const auto close =
        open < 0 ? -1 : formula.indexOf(QLatin1Char('}'), open + 1);
    if (open < 0 || close < 0) {
      result += formula.mid(at);
      break;
    }
    result += formula.mid(at, open - at);
    const auto name = formula.mid(open + 1, close - open - 1);
    at = close + 1;
    if (name == QLatin1String("out")) {
      if (binding.output.isEmpty())
        return std::nullopt;
      result += binding.output;
      continue;
    }
    bool bound = false;
    for (const auto &[input, value] : binding.inputs)
      if (input == name) {
        result += value;
        bound = true;
        break;
      }
    if (!bound)
      result += formula.mid(open, close - open + 1);
  }
  return result;
}

/// A formula with the braces of its placeholders dropped: `{out} = {a} + {b}`
/// reads `out = a + b`.
QString formulaText(const QString &formula) {
  QString text = formula;
  text.remove(QLatin1Char('{')).remove(QLatin1Char('}'));
  return text;
}

class Writer {
public:
  explicit Writer(bool rightToLeft)
      : direction_(rightToLeft ? QStringLiteral("rtl")
                               : QStringLiteral("ltr")) {}

  /// An operation: its opcode, which no language translates, and its category.
  void title(const QString &opcode, const QString &group) {
    html_ << QStringLiteral("<h2 dir=\"ltr\">%1 <span class=\"family\">[%2]"
                            "</span></h2>")
                 .arg(esc(opcode), esc(group));
    plain_ << QStringLiteral("%1  [%2]").arg(opcode, group);
  }
  /// A topic, titled in the reader's language.
  void topicTitle(const QString &text) {
    html_
        << QStringLiteral("<h2 dir=\"%1\">%2</h2>").arg(direction_, esc(text));
    plain_ << text;
  }
  void meta(const QString &text) {
    html_ << QStringLiteral("<p dir=\"%1\" class=\"meta\">%2</p>")
                 .arg(direction_, esc(text));
    plain_ << text;
  }
  void heading(const QString &text) {
    html_
        << QStringLiteral("<h3 dir=\"%1\">%2</h3>").arg(direction_, esc(text));
    plain_ << QString() << text;
  }
  void paragraph(const QString &text) {
    html_ << QStringLiteral("<p dir=\"%1\">%2</p>").arg(direction_, esc(text));
    plain_ << QStringLiteral("  ") + text;
  }
  /// Lines of code, left to right in any language.
  void code(const QStringList &lines) {
    QStringList escaped;
    for (const auto &line : lines)
      escaped << esc(line);
    html_ << QStringLiteral("<pre dir=\"ltr\">%1</pre>")
                 .arg(escaped.join(QLatin1Char('\n')));
    for (const auto &line : lines)
      plain_ << QStringLiteral("  ") + line;
  }
  void bullets(const QStringList &items) {
    QString list = QStringLiteral("<ul dir=\"%1\">").arg(direction_);
    for (const auto &item : items) {
      list += QStringLiteral("<li>%1</li>").arg(esc(item));
      plain_ << QStringLiteral("  - ") + item;
    }
    html_ << list + QStringLiteral("</ul>");
  }
  void fact(const QString &label, const QString &value) {
    html_ << QStringLiteral("<p dir=\"%1\"><b>%2:</b> <code dir=\"ltr\">%3"
                            "</code></p>")
                 .arg(direction_, esc(label), esc(value));
    plain_ << QStringLiteral("%1: %2").arg(label, value);
  }
  /// Terms and what they are: an operation's inputs, a topic's notation. The
  /// term is code, the text is the reader's language.
  void terms(const QList<std::pair<QString, QString>> &rows) {
    QString table;
    for (const auto &[term, text] : rows) {
      table += QStringLiteral("<tr><td dir=\"ltr\"><code>%1</code></td>"
                              "<td dir=\"%2\">%3</td></tr>")
                   .arg(esc(term), direction_, esc(text));
      plain_ << QStringLiteral("  %1 — %2").arg(term, text);
    }
    if (!table.isEmpty())
      html_ << QStringLiteral("<table cellspacing=\"4\">%1</table>").arg(table);
  }
  void example(const QString &operation, const QString &beforeLabel,
               const QString &before, const QString &afterLabel,
               const QString &after, const QString &note) {
    html_ << QStringLiteral("<pre dir=\"ltr\" class=\"asm\">%1</pre>")
                 .arg(esc(operation));
    plain_ << QStringLiteral("  ") + operation;
    QString rows;
    for (const auto &[label, state] :
         {std::pair{beforeLabel, before}, std::pair{afterLabel, after}}) {
      if (state.isEmpty())
        continue;
      rows += QStringLiteral("<tr><td dir=\"%1\" class=\"state\">%2</td>"
                             "<td dir=\"ltr\"><code>%3</code></td></tr>")
                  .arg(direction_, esc(label), esc(state));
      plain_ << QStringLiteral("    %1: %2").arg(label, state);
    }
    if (!rows.isEmpty())
      html_ << QStringLiteral("<table cellspacing=\"4\">%1</table>").arg(rows);
    if (!note.isEmpty()) {
      html_ << QStringLiteral("<p dir=\"%1\" class=\"note\">%2</p>")
                   .arg(direction_, esc(note));
      plain_ << QStringLiteral("    ") + note;
    }
  }
  /// Other entries, each a link to it.
  void links(const QString &label, const QStringList &names) {
    QStringList anchors;
    for (const auto &name : names)
      anchors << QStringLiteral("<a href=\"%1:%2\">%3</a>")
                     .arg(QLatin1String(IRLinkScheme), name.toHtmlEscaped(),
                          esc(name));
    html_ << QStringLiteral("<p dir=\"%1\"><b>%2:</b> <span dir=\"ltr\">%3"
                            "</span></p>")
                 .arg(direction_, esc(label),
                      anchors.join(QStringLiteral(", ")));
    plain_ << QStringLiteral("%1: %2").arg(label,
                                           names.join(QStringLiteral(", ")));
  }
  void footnote(const QString &text) {
    html_ << QStringLiteral("<p dir=\"%1\" class=\"fallback\"><i>%2</i></p>")
                 .arg(direction_, esc(text));
    plain_ << QString() << text;
  }

  QString html() const { return html_.join(QLatin1Char('\n')); }
  QString plain() const { return plain_.join(QLatin1Char('\n')); }

private:
  static QString esc(const QString &text) { return text.toHtmlEscaped(); }

  const QString direction_;
  QStringList html_, plain_;
};

void writeOperation(Writer &out, const QJsonObject &labels,
                    const QJsonObject &entry,
                    const std::optional<IRHelpRow> &row) {
  const auto label = [&](const char *id) { return field(labels, id); };

  out.title(field(entry, "opcode"), field(entry, "group_name"));
  // `low` and `med` are NeverD's names for its two levels, which no language
  // translates.
  QStringList levels;
  for (const auto &name : strings(entry.value(QLatin1String("levels"))))
    levels << (name == QLatin1String("low")   ? QStringLiteral("LowIR")
               : name == QLatin1String("med") ? QStringLiteral("MedIR")
                                              : name);
  if (!levels.isEmpty())
    out.meta(label("levels") + QStringLiteral(": ") +
             levels.join(QStringLiteral(", ")));

  out.heading(label("summary"));
  out.paragraph(field(entry, "summary"));

  const auto operation = field(entry, "operation");
  const auto inputs = inputsOf(entry);
  if (!operation.isEmpty()) {
    out.heading(label("operation"));
    out.code({formulaText(operation)});
    if (row)
      if (const auto binding = bind(inputs, *row))
        if (const auto text = instantiate(operation, *binding)) {
          out.heading(label("instance"));
          out.code({*text});
          if (!binding->sizes.isEmpty())
            out.fact(label("sizes"), binding->sizes.join(QStringLiteral(", ")));
        }
  }
  if (!inputs.isEmpty()) {
    out.heading(label("inputs"));
    QList<std::pair<QString, QString>> rows;
    for (const auto &input : inputs)
      rows.append(
          {input.variadic ? input.name + QStringLiteral("…") : input.name,
           input.text});
    out.terms(rows);
  }
  if (const auto output = entry.value(QLatin1String("output")).toObject();
      !output.isEmpty()) {
    out.heading(label("output"));
    out.paragraph(field(output, "text"));
  }
  if (const auto examples = entry.value(QLatin1String("examples")).toArray();
      !examples.isEmpty()) {
    out.heading(label("examples"));
    for (const auto &item : examples) {
      const auto example = item.toObject();
      out.example(field(example, "op"), label("before"),
                  stateLine(example.value(QLatin1String("before"))),
                  label("after"),
                  stateLine(example.value(QLatin1String("after"))),
                  field(example, "note"));
    }
  }
  if (const auto notes = strings(entry.value(QLatin1String("notes")));
      !notes.isEmpty()) {
    out.heading(label("notes"));
    out.bullets(notes);
  }
}

void writeTopic(Writer &out, const QJsonObject &entry) {
  out.topicTitle(field(entry, "title"));
  for (const auto &paragraph :
       strings(entry.value(QLatin1String("paragraphs"))))
    out.paragraph(paragraph);
  QList<std::pair<QString, QString>> rows;
  for (const auto &item : entry.value(QLatin1String("items")).toArray()) {
    const auto term = item.toObject();
    rows.append({field(term, "term"), field(term, "text")});
  }
  out.terms(rows);
}

} // namespace

IRHelpDocument presentIRHelp(const QJsonObject &reply,
                             const std::optional<IRHelpRow> &row) {
  IRHelpDocument document;
  document.rightToLeft =
      QLocale(field(reply, "language")).textDirection() == Qt::RightToLeft;
  const auto labels = reply.value(QLatin1String("labels")).toObject();
  const auto label = [&](const char *id) { return field(labels, id); };

  const auto entry = reply.value(QLatin1String("entry")).toObject();
  document.found =
      reply.value(QLatin1String("found")).toBool() && !entry.isEmpty();
  if (!document.found) {
    document.message = field(reply, "message");
    return document;
  }

  Writer out(document.rightToLeft);
  document.topic = field(reply, "kind") == QLatin1String("topic");
  if (document.topic) {
    document.name = field(entry, "topic");
    document.title = field(entry, "title");
    writeTopic(out, entry);
  } else {
    document.name = field(entry, "opcode");
    document.title = document.name;
    writeOperation(out, labels, entry, row);
  }
  document.links = strings(entry.value(QLatin1String("see")));
  if (!document.links.isEmpty())
    out.links(label("see_also"), document.links);
  if (entry.value(QLatin1String("fallback")).toBool())
    out.footnote(label("fallback"));

  document.html = out.html();
  document.plain = out.plain();
  return document;
}

std::optional<IRLine> parseIRLine(const QString &representation,
                                  const QString &line) {
  static const QRegularExpression opcodeShape(
      QStringLiteral("^[A-Z][A-Z0-9_]*$"));
  static const QRegularExpression space(QStringLiteral("\\s"));
  const auto text = line.trimmed();
  const auto end = text.indexOf(space);
  const auto word = end < 0 ? text : text.left(end);
  if (!opcodeShape.match(word).hasMatch())
    return std::nullopt;
  IRLine result;
  result.opcode = word;
  // LowIR spells its operands as numbers (space, offset and size), which say
  // nothing a reader could set against the formula.
  if (representation != QLatin1String("med"))
    return result;

  IRHelpRow row;
  if (word == QLatin1String("PHI")) {
    // "PHI output = [b1:value, b2:value]": the values, with the block each
    // comes from, are the inputs.
    static const QRegularExpression phi(
        QStringLiteral("^PHI\\s+(\\S+)\\s*=\\s*\\[(.*)\\]"));
    const auto match = phi.match(text);
    if (!match.hasMatch())
      return result;
    row.output = match.captured(1);
    row.inputs =
        match.captured(2).split(QStringLiteral(", "), Qt::SkipEmptyParts);
    result.row = row;
    return result;
  }
  // "OPCODE[ output =][ input...][ ; note]", the words of which hold no space.
  auto body = text;
  if (const auto note = body.indexOf(QLatin1Char(';')); note >= 0)
    body = body.left(note);
  const auto words = body.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  qsizetype input = 1;
  if (words.size() >= 3 && words.at(2) == QLatin1String("=")) {
    row.output = words.at(1);
    input = 3;
  }
  row.inputs = words.mid(input);
  result.row = row;
  return result;
}

QString irTopicOf(const QString &representation) {
  if (representation == QLatin1String("low"))
    return QStringLiteral("lowir");
  if (representation == QLatin1String("med"))
    return QStringLiteral("medir");
  return {};
}

} // namespace neverd::gui
