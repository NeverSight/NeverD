//===- IRHelpView.cpp - What a LowIR or MedIR operation does --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Asks the worker's `ir_help` for one name in the interface language and lays
/// the reply out with presentIRHelp. The reference is the engine's own and is
/// the same for every user, so replies are kept by language and name and a
/// change of language or of the row shown never waits on the worker again for
/// an entry already read.
//===----------------------------------------------------------------------===//

#include "IRHelpView.h"

#include "../Config.h"
#include "DiagnosticText.h"
#include "Language.h"
#include "QueryService.h"
#include "Session.h"
#include "Theme.h"

#include <QEvent>
#include <QMetaObject>
#include <QPointer>
#include <QTextCursor>
#include <QTextDocument>
#include <QUrl>

namespace neverd::gui {

IRHelpView::IRHelpView(Session &session, QWidget *parent)
    : QTextBrowser(parent), session_(session) {
  setObjectName(QStringLiteral("irExplanation"));
  setOpenLinks(false);
  setOpenExternalLinks(false);
  connect(this, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
    if (url.scheme() == QLatin1String(IRLinkScheme) && !url.path().isEmpty())
      emit entryActivated(url.path());
  });
  applyStyle();
  connect(&Theme::instance(), &Theme::changed, this, &IRHelpView::applyStyle);
  // A worker that starts, restarts or opens a project answers again.
  connect(&session_, &Session::stateChanged, this, [this] {
    if (available() != availableShown_)
      refresh();
  });
  connect(&session_.queries(), &QueryService::contextChanged, this,
          [this] { refresh(); });
  retranslate();
  showHint();
}

void IRHelpView::styleDocument(QTextDocument &document) {
  // The explanation is rich text, so its look comes from a style sheet of the
  // workbench's colors and the disassembly font, not from fixed values.
  auto &theme = Theme::instance();
  document.setDocumentMargin(
      ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing);
  document.setDefaultStyleSheet(
      QStringLiteral(
          "h2 { color: %4; font-size: large;"
          " margin-top: 0px; margin-bottom: 2px; }"
          "h3 { color: %4; font-size: medium; font-weight: bold;"
          " margin-top: 10px; margin-bottom: 3px; }"
          "p { line-height: 125%; margin-top: 2px; margin-bottom: 2px; }"
          "ul { margin-top: 2px; margin-bottom: 2px; }"
          "pre { font-family: '%1'; margin-top: 3px;"
          " margin-bottom: 3px; }"
          "code { font-family: '%1'; }"
          ".asm { color: %2; font-weight: 600;"
          " margin-bottom: 0px; }"
          ".family, .meta, .note, .state, .fallback"
          " { color: %3; }"
          ".family { font-size: medium; font-weight: normal; }"
          ".fallback { margin-top: 12px; }")
          .arg(theme.codeFont().family(),
               theme.color(ColorRole::ListingMnemonic).name(),
               theme.chrome("SecondaryText").name(),
               theme.chrome("TabActiveText").name()));
}

void IRHelpView::retranslate() {
  setAccessibleName(tr("Operation explanation"));
}

void IRHelpView::changeEvent(QEvent *event) {
  QTextBrowser::changeEvent(event);
  if (event->type() != QEvent::LanguageChange)
    return;
  retranslate();
  // The reference is written in every language, so the entry is asked for
  // again in the new one; that waits until every widget has been told of it
  // and the language is saved.
  const QPointer<IRHelpView> self(this);
  QMetaObject::invokeMethod(
      this,
      [self] {
        if (self)
          self->refresh();
      },
      Qt::QueuedConnection);
}

void IRHelpView::applyStyle() {
  styleDocument(*document());
  if (document_.found)
    render();
}

bool IRHelpView::available() const {
  return session_.connected() && session_.reportsIRHelp();
}

void IRHelpView::showEntry(const QString &name,
                           const std::optional<IRHelpRow> &row) {
  if (!name.isEmpty() && name == name_ && row == row_ && document_.found)
    return;
  name_ = name;
  row_ = row;
  refresh();
}

void IRHelpView::showHint() {
  name_.clear();
  row_.reset();
  forgetRequest();
  showMessage(tr("Select an operation to see what it does."));
}

void IRHelpView::forgetRequest() {
  // What is on its way is no longer wanted: its reply is kept but not shown.
  ++generation_;
  pending_.clear();
}

void IRHelpView::showMessage(const QString &text) {
  document_ = {};
  setPlainText(text);
  emit documentChanged();
}

void IRHelpView::refresh() {
  availableShown_ = available();
  if (name_.isEmpty()) {
    forgetRequest();
    showMessage(tr("Select an operation to see what it does."));
    return;
  }
  if (!availableShown_) {
    forgetRequest();
    showMessage(tr("This engine does not provide the IR reference."));
    return;
  }
  const auto language = currentLanguage();
  const auto key = language + QLatin1Char('\n') + name_;
  if (const auto kept = replies_.constFind(key); kept != replies_.cend()) {
    forgetRequest();
    present(*kept);
    return;
  }
  // Every request the session has in flight changes its state, which can
  // ask for the entry again: one that is on its way is not asked for twice.
  // Its reply is shown with the row the view holds when it arrives.
  if (pending_ == key)
    return;
  pending_ = key;
  const auto generation = ++generation_;
  session_.read(
      QStringLiteral("ir_help"), {{"name", name_}, {"language", language}},
      this,
      [this, generation, key](const QJsonObject &reply) {
        if (reply.value(QLatin1String("schema_version")).toInt() == 1)
          replies_.insert(key, reply);
        if (generation != generation_)
          return;
        pending_.clear();
        present(reply);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation != generation_)
          return;
        pending_.clear();
        showFailure(message);
      });
}

void IRHelpView::present(const QJsonObject &reply) {
  if (reply.value(QLatin1String("schema_version")).toInt() != 1) {
    showMessage(tr("The engine returned an invalid IR reference reply."));
    return;
  }
  document_ = presentIRHelp(reply, row_);
  render();
}

void IRHelpView::render() {
  if (!document_.found) {
    const auto message = document_.message;
    showMessage(message.isEmpty()
                    ? tr("The IR reference has no entry for this operation.")
                    : message);
    return;
  }
  setHtml(document_.html);
  moveCursor(QTextCursor::Start);
  emit documentChanged();
}

void IRHelpView::showFailure(const QString &message) {
  showMessage(
      tr("Could not load the IR reference: %1").arg(workerDiagnostic(message)));
}

} // namespace neverd::gui
