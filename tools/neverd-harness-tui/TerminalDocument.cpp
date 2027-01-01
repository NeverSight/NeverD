//===- TerminalDocument.cpp - Source and VM evidence --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Present saved script pages and request another view of the same object.

#include "TerminalDocument.h"

#include "../common/binary/ResourceLimits.h"
#include "TerminalScreen.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <utility>

namespace neverd::harness::terminal {
bool DocumentTarget::members() const {
  return Language == "java" || Language == "python";
}

bool DocumentTarget::supported() const {
  return members() || Language == "lua" || Language == "web" ||
         Language == "wasm" || Language == "cil";
}

bool DocumentTarget::instructions() const { return Language != "web"; }

namespace {
QString labelFor(const QString &view) {
  if (view == "components")
    return guiText("EvidenceView", "Components");
  if (view == "functions")
    return guiText("EvidenceView", "Functions");
  if (view == "source")
    return guiText("EvidenceView", "Source");
  return guiText("EvidenceView", "Instructions");
}

QString componentLabel() { return guiText("EvidenceView", "Component ID"); }
QString functionLabel() { return guiText("EvidenceView", "Function ID"); }
QString findLabel() { return guiText("CodeEditor", "Find"); }

QString rowLabel(const QString &view, int offset) {
  const auto label = view == "instructions"
                         ? guiText("EvidenceView", "VM row %1")
                         : guiText("EvidenceView", "L%1");
  return label.arg(qint64(offset) + 1);
}

bool singleLine(const QString &text) {
  return !text.contains('\n') && !text.contains('\r') &&
         !text.contains(QChar::LineSeparator) &&
         !text.contains(QChar::ParagraphSeparator);
}

constexpr int kFilterLimit = limits::binary_tools::kToolsFilterMaxLength;

bool listing(DocumentPage &page, const QJsonObject &result, int offset) {
  const auto columns = result["columns"].toArray();
  const auto rows = result["rows"].toArray();
  const int total = result["total"].toInt(-1);
  const auto end = offset + rows.size();
  if (!result["rows"].isArray() || columns.size() < 2 ||
      columns.at(0) != "id" || columns.at(1) != "name" || end > total ||
      (end == total) != (page.Next < 0) || (end < total && page.Next != end))
    return false;
  if (page.Matches ? columns != QJsonArray{"id", "name", "offset", "text"}
                   : columns.at(2) == "offset")
    return false;
  int sources = -1, instructions = -1;
  for (int i = 2; i < columns.size(); ++i) {
    if (columns[i] == "source_lines")
      sources = i;
    if (columns[i] == "instructions")
      instructions = i;
  }
  const bool members = page.View == "components";
  // One function may supply many hits. A result identifies a particular
  // line within it, independently of the cursor through the hit list.
  QSet<std::pair<int, int>> seen;
  for (const auto &entry : rows) {
    const auto cells = entry.toArray();
    const int id = cells.at(0).toInt(-1);
    const int line = page.Matches ? cells.at(2).toInt(-1) : -1;
    if (cells.size() != columns.size() || id < 0 || !cells[1].isString() ||
        seen.contains({id, line}))
      return false;
    seen.insert({id, line});
    const auto name = plain(cells[1].toString());
    if (page.Matches) {
      if (line < 0 || !cells[3].isString() ||
          (page.Target.Language == "web" && id != 0))
        return false;
      page.Rows.append(DocumentRow{
          id, name, page.View, {}, line, plain(cells[3].toString())});
      continue;
    }
    QString view;
    if (members)
      view = "functions";
    else if (sources >= 0 && cells[sources].toInt() > 0)
      view = "source";
    else if (page.Target.instructions() && instructions >= 0 &&
             cells[instructions].toInt() > 0)
      view = "instructions";
    QStringList fields;
    for (int i = 2; i < cells.size(); ++i) {
      const auto value = plain(cells[i].toVariant().toString());
      if (value.isEmpty())
        continue;
      if (i == sources || i == instructions)
        fields << labelFor(i == sources ? "source" : "instructions") + " " +
                      value;
      else
        fields << value;
    }
    page.Rows.append(DocumentRow{id, name, view, fields});
  }
  page.Title += " · " + QString::number(end) + " / " + QString::number(total);
  return true;
}
} // namespace

QString DocumentRow::location() const { return rowLabel(View, Offset); }

QString documentFilterError(const QString &filter) {
  if (filter.isEmpty() || !singleLine(filter))
    return guiText("neverd::harness::ProjectGit",
                   "Enter a single line of text.");
  // The worker counts Unicode scalar values. A supplementary character
  // occupies two UTF-16 code units in a QString.
  if (filter.size() > 2 * kFilterLimit || filter.toUcs4().size() > kFilterLimit)
    return guiText("neverd::harness::HarnessController",
                   "Use at most %1 characters for this search.")
        .arg(kFilterLimit);
  return {};
}

std::optional<DocumentPage> documentPage(const QVariantMap &record,
                                         const QVariantList &objects,
                                         const QString &header) {
  const auto representation = field(record, "representation");
  const bool list = representation == "script-list";
  if ((!list && representation != "script-read") ||
      field(record, "id").isEmpty() || !record.value("complete").toBool() ||
      !record.value("successful").toBool() ||
      !field(record, "issue").isEmpty() || field(record, "revision").isEmpty())
    return {};

  DocumentPage page;
  auto &target = page.Target;
  target.Object = field(record, "objectId");
  target.Parent.Id = field(record, "id");
  for (const auto &item : objects) {
    const auto row = item.toMap();
    if (field(row, "id") == target.Object) {
      target.Language = field(row, "scriptLanguage");
      break;
    }
  }
  const auto args = QJsonValue::fromVariant(record.value("arguments"));
  if (target.Object.isEmpty() || !target.supported() || !args.isObject())
    return {};
  const auto request = args.toObject();
  const auto text = field(record, "text");
  const auto split = text.indexOf('\n');
  const bool continued = record.value("offset").toLongLong() > 0;
  const bool moreBytes = record.value("nextOffset").toLongLong() >= 0;
  // Only a complete list/JSON reply or the very first line of a saved
  // header + body may supply IDs. Later byte pages are always source text.
  if ((continued && (list || header.isEmpty())) ||
      (!continued && moreBytes && (list || split <= 0)))
    return {};
  const auto json =
      continued ? header : (list || split < 0 ? text : text.left(split));
  const auto result = QJsonDocument::fromJson(json.toUtf8()).object();
  const int offset = result["offset"].toInt(-1);
  if (result["revision"] != field(record, "revision") ||
      result["language"] != target.Language || offset < 0 ||
      offset !=
          request.value("offset").toInt(request.contains("offset") ? -1 : 0) ||
      !result["complete"].isBool())
    return {};
  if (!result["complete"].toBool()) {
    page.Next = result["next_offset"].toInt(-1);
    if (page.Next <= offset)
      return {};
  }
  page.Matches = list && request["part"] == "matches";
  if (list) {
    page.Filter = request["filter"].toString();
    if ((request.contains("filter") && !request["filter"].isString()) ||
        (!page.Filter.isEmpty() &&
         !documentFilterError(page.Filter).isEmpty()) ||
        request.contains("function"))
      return {};
  }
  if (list && !page.Matches) {
    page.View =
        request.contains("part") ? request["part"].toString() : "functions";
    if (!page.list() || (page.View == "components" && !target.members()) ||
        (result.contains("part") && result["part"] != page.View) ||
        request.contains("view"))
      return {};
  } else {
    page.View = result["view"].toString();
    if ((page.View != "source" &&
         !(target.instructions() && page.View == "instructions")) ||
        (request.contains("view") && request["view"] != page.View) ||
        (page.Matches &&
         (page.Filter.isEmpty() || result["part"] != "matches" ||
          !request.contains("view"))))
      return {};
  }
  if (!list && (request.contains("part") || request.contains("filter")))
    return {};
  page.Title = labelFor(page.View);
  if (!page.Filter.isEmpty()) {
    page.Title = findLabel() + " · " + page.Title;
    page.Locations << plain(page.Filter);
  }
  if (page.View != "components" && target.members()) {
    target.Component = result["component"].toInt(-1);
    if (target.Component < 0)
      return {};
    page.Locations << componentLabel() + " " +
                          QString::number(target.Component);
  } else if (!result["component"].isNull() &&
             !result["component"].isUndefined()) {
    return {};
  }
  if (request.contains("component") &&
      (target.Component < 0 || request["component"] != target.Component))
    return {};
  if (list) {
    if (!listing(page, result, offset))
      return {};
  } else {
    target.Function = result["function"].toInt(-1);
    if (target.Function < 0 || (request.contains("function") &&
                                request["function"] != target.Function))
      return {};
    if (!continued && split < 0 && !result["text"].isString())
      return {};
    page.Text = continued   ? text
                : split < 0 ? result["text"].toString()
                            : text.mid(split + 1);
    page.Syntax =
        syntax::documentLanguage(target.Language, result["dialect"].toString(),
                                 page.View, target.Function);
    auto location = functionLabel() + " " + QString::number(target.Function);
    const auto name = plain(result["name"].toString());
    if (!name.isEmpty())
      location += "  " + name;
    const int original = result["original_line"].toInt();
    location +=
        "  ·  " + rowLabel(page.View, target.Language == "web" && original > 0
                                          ? original - 1
                                          : offset);
    page.Locations << location;
    if (moreBytes)
      page.Next = -1;
  }
  return page;
}

void WorkspaceScreen::requestDocument(const DocumentTarget &target,
                                      const QString &view, int offset,
                                      const QString &filter) {
  const bool names = view == "components" || view == "functions";
  const bool list = names || !filter.isEmpty();
  QJsonObject args{{names ? "part" : "view", view}};
  if (!filter.isEmpty()) {
    if (!names)
      args["part"] = "matches";
    args["filter"] = filter;
  }
  if (view != "components" && target.Component >= 0)
    args["component"] = target.Component;
  if (!list && target.Function >= 0)
    args["function"] = target.Function;
  if (offset > 0)
    args["offset"] = offset;
  inspectQuery(
      target.Object,
      QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact)),
      list ? "script-list" : "script-read", labelFor(view), target.Parent);
}

void WorkspaceScreen::documentMenu(DocumentTarget target) {
  picker(guiText("Main", "Function evidence") + "  ·  " + target.Language);
  Back = [this] { inspect(); };
  auto add = [this, target](const QString &view) {
    choose(labelFor(view),
           [this, target, view] { requestDocument(target, view); });
  };
  if (target.members())
    add("components");
  add("functions");
  add("source");
  if (target.instructions())
    add("instructions");
  choose(findLabel(), [this, target] {
    documentSearch(target, "source", {},
                   [this, target] { documentMenu(target); });
  });
  const auto idField = [this, target](bool member) {
    const auto title = member ? componentLabel() : functionLabel();
    const int id = member ? target.Component : target.Function;
    const auto text = id < 0 ? QString{} : QString::number(id);
    choose(title + "  " + text, [this, target, member, title, text] {
      ask(title, text, [this, target, member](const QString &value) {
        bool ok = false;
        const int id = value.isEmpty() ? -1 : value.toInt(&ok);
        if (!value.isEmpty() && (!ok || id < 0)) {
          Feedback = guiText("neverd::harness::HarnessController",
                             "Invalid script inspection parameters.");
          return false;
        }
        auto next = target;
        if (member && id != target.Component) {
          next.Component = id;
          next.Function = -1;
        } else if (!member) {
          next.Function = id;
        }
        documentMenu(next);
        return false;
      });
      Back = [this, target] { documentMenu(target); };
    });
  };
  if (target.members())
    idField(true);
  idField(false);
}

void WorkspaceScreen::documentSearch(DocumentTarget target, QString scope,
                                     QString filter, Action back) {
  picker(findLabel() + "  ·  " + target.Language);
  Back = back;
  const auto add = [this, target, scope, filter, back](const QString &view) {
    if (view == scope)
      Selected = static_cast<int>(Choices.size());
    const auto title = labelFor(view);
    choose(title, [this, target, view, title, filter, back] {
      ask(findLabel() + "  ·  " + title, filter,
          [this, target, view](const QString &value) {
            Feedback = documentFilterError(value);
            if (!Feedback.isEmpty())
              return false;
            requestDocument(target, view, 0, value);
            return false;
          });
      FilterPaste.emplace();
      Back = [this, target, view, back] {
        documentSearch(target, view, QString::fromStdString(FieldValue), back);
      };
    });
  };
  if (target.members())
    add("components");
  add("functions");
  add("source");
  if (target.instructions())
    add("instructions");
}

void WorkspaceScreen::documentActions(const DocumentPage &page, int choice) {
  const auto &target = page.Target;
  if (choice >= 0 && choice < page.Rows.size())
    Selected = choice;
  for (const auto &row : page.Rows) {
    auto next = target;
    next.Parent.Choice = static_cast<int>(Choices.size());
    if (page.View == "components")
      next.Component = row.Id;
    else
      next.Function = row.Id;
    auto caption = QString::number(row.Id) + "  " + row.Name;
    if (page.Matches) {
      caption = row.location() + "  " + row.Excerpt + "  ·  " + caption;
    } else {
      caption +=
          "  ·  " + (row.View.isEmpty() ? guiText("Main", "Function evidence")
                                        : labelFor(row.View));
    }
    choose(caption, [this, next, view = row.View, offset = row.Offset] {
      if (view.isEmpty())
        documentMenu(next);
      else
        requestDocument(next, view, offset);
    });
  }
  if (page.Next >= 0)
    choose(guiText("EvidenceView", "Read next page"),
           [this, target, view = page.View, offset = page.Next,
            filter = page.Filter] {
             requestDocument(target, view, offset, filter);
           });
  if (!page.list() && target.instructions()) {
    const QString other = page.View == "source" ? "instructions" : "source";
    choose(labelFor(other),
           [this, target, other] { requestDocument(target, other); });
  }
  choose(findLabel(),
         [this, target, scope = page.View, filter = page.Filter, back = Back] {
           documentSearch(target, scope, filter, back);
         });
  choose(guiText("Main", "Function evidence") + "  ·  " + target.Language,
         [this, target] { documentMenu(target); });
}
} // namespace neverd::harness::terminal
