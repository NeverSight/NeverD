//===- InstructionHelpText.cpp - The instruction reference as text --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One pass over the reply writes the rich text and the plain text together,
/// so the document and what Copy puts on the clipboard cannot drift apart.
//===----------------------------------------------------------------------===//

#include "InstructionHelpText.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QLocale>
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

/// Machine state as `name=value, ...`, in the order the entry gives it.
QString stateLine(const QJsonValue &pairs) {
  QStringList parts;
  for (const auto &item : pairs.toArray()) {
    const auto pair = item.toArray();
    if (pair.size() == 2 && pair[0].isString() && pair[1].isString())
      parts << pair[0].toString() + QLatin1Char('=') + pair[1].toString();
  }
  return parts.join(QStringLiteral(", "));
}

class Writer {
public:
  explicit Writer(bool rightToLeft)
      : direction_(rightToLeft ? QStringLiteral("rtl")
                               : QStringLiteral("ltr")) {}

  void title(const QString &mnemonic, const QString &family) {
    html_ << QStringLiteral("<h2 dir=\"ltr\">%1 <span class=\"family\">[%2]"
                            "</span></h2>")
                 .arg(esc(mnemonic), esc(family));
    plain_ << QStringLiteral("%1  [%2]").arg(mnemonic, family);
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
  void example(const QString &assembly, const QString &beforeLabel,
               const QString &before, const QString &afterLabel,
               const QString &after, const QString &note) {
    html_ << QStringLiteral("<pre dir=\"ltr\" class=\"asm\">%1</pre>")
                 .arg(esc(assembly));
    plain_ << QStringLiteral("  ") + assembly;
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

} // namespace

InstructionHelpDocument presentInstructionHelp(const QJsonObject &reply) {
  InstructionHelpDocument document;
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
  const QString mnemonic = field(entry, "mnemonic");
  document.title = mnemonic;
  out.title(mnemonic, field(reply, "family_name"));

  QStringList meta;
  if (const auto target = field(entry, "alias_of"); !target.isEmpty())
    meta << label("alias_of").replace(QStringLiteral("{target}"), target);
  if (const auto group = field(entry, "group_name"); !group.isEmpty())
    meta << label("group") + QStringLiteral(": ") + group;
  if (!meta.isEmpty())
    out.meta(meta.join(QStringLiteral("  ·  ")));
  for (const auto &item : reply.value(QLatin1String("prefixes")).toArray()) {
    const auto prefix = item.toObject();
    out.meta(label("prefix") + QLatin1Char(' ') + field(prefix, "mnemonic") +
             QStringLiteral(": ") + field(prefix, "summary"));
  }

  out.heading(label("summary"));
  out.paragraph(field(entry, "summary"));
  if (const auto operation = field(entry, "operation"); !operation.isEmpty()) {
    out.heading(label("operation"));
    out.code({operation});
  }
  if (const auto forms = strings(entry.value(QLatin1String("forms")));
      !forms.isEmpty()) {
    out.heading(label("forms"));
    out.code(forms);
  }
  const auto flags = entry.value(QLatin1String("flags")).toObject();
  for (const auto &[key, id] :
       {std::pair{"writes", "flags_written"}, std::pair{"reads", "flags_read"},
        std::pair{"undefined", "flags_undefined"}})
    if (const auto names = strings(flags.value(QLatin1String(key)));
        !names.isEmpty())
      out.fact(label(id), names.join(QStringLiteral(", ")));
  if (const auto tips = strings(entry.value(QLatin1String("tips")));
      !tips.isEmpty()) {
    out.heading(label("tips"));
    out.bullets(tips);
  }
  if (const auto examples = entry.value(QLatin1String("examples")).toArray();
      !examples.isEmpty()) {
    out.heading(label("examples"));
    for (const auto &item : examples) {
      const auto example = item.toObject();
      out.example(field(example, "asm"), label("before"),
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
  if (const auto see = strings(entry.value(QLatin1String("see")));
      !see.isEmpty())
    out.fact(label("see_also"), see.join(QStringLiteral(", ")));
  if (entry.value(QLatin1String("fallback")).toBool())
    out.footnote(label("fallback"));

  document.html = out.html();
  document.plain = out.plain();
  return document;
}

} // namespace neverd::gui
