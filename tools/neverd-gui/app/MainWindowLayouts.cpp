//===- MainWindowLayouts.cpp - Named workspace layouts --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep named pane arrangements separate from the auto-saved desktop.
//===----------------------------------------------------------------------===//
#include "../Config.h"
#include "CommandInput.h"
#include "Icons.h"
#include "MainWindow.h"
#include "SingleLineText.h"

#include <QAbstractButton>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QSaveFile>
#include <QTextDocument>

namespace neverd::gui {
namespace {
QString savedKey(const QString &name) {
  return QStringLiteral("named:") + name;
}

QString catalogPath(const QString &desktop) {
  return QFileInfo(desktop).dir().filePath(QStringLiteral("workspaces.json"));
}

// Names are JSON keys, never paths. An unreadable catalog is not an empty one.
std::optional<QJsonObject> readLayouts(const QString &desktop) {
  QFile file(catalogPath(desktop));
  if (!file.exists())
    return QJsonObject{};
  if (!file.open(QIODevice::ReadOnly))
    return std::nullopt;
  const auto doc = QJsonDocument::fromJson(file.readAll());
  if (!doc.isObject())
    return std::nullopt;
  const auto layouts = doc.object();
  for (auto it = layouts.begin(); it != layouts.end(); ++it)
    if (it.key().trimmed().isEmpty() ||
        it.value()
            .toObject()
            .value(QStringLiteral("mainWindows"))
            .toArray()
            .isEmpty())
      return std::nullopt;
  return layouts;
}

bool writeLayouts(const QString &desktop, const QJsonObject &layouts) {
  QSaveFile file(catalogPath(desktop));
  const auto bytes = QJsonDocument(layouts).toJson(QJsonDocument::Compact);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() &&
         file.commit();
}

bool confirmLayoutChange(QWidget *parent, const QString &title,
                         const QString &question) {
  QMessageBox box(QMessageBox::Question, title, {},
                  QMessageBox::Yes | QMessageBox::Cancel, parent);
  // The workbench draws its own title even where native alerts omit it.
  box.QWidget::setWindowTitle(title);
  box.setTextFormat(Qt::PlainText);
  box.setText(question);
  box.button(QMessageBox::Yes)->setText(title);
  box.setDefaultButton(QMessageBox::Cancel);
  box.setEscapeButton(QMessageBox::Cancel);
  return box.exec() == QMessageBox::Yes;
}
} // namespace

void MainWindow::populateWorkspaceMenu(QMenu *menu, QAction *before) {
  auto *rename = actions_.menu(QStringLiteral("LayoutRename"));
  auto *remove = actions_.menu(QStringLiteral("LayoutDelete"));
  rename->clear();
  remove->clear();
  for (auto *list : {menu, rename, remove})
    list->setToolTipsVisible(true);
  for (auto *item : menu->actions()) {
    if (item->property("workspace").toBool()) {
      menu->removeAction(item);
      item->deleteLater();
    } else if (item->shortcuts().isEmpty() && !item->statusTip().isEmpty()) {
      // Explain the built-in commands instead of repeating their titles.
      item->setToolTip(item->statusTip());
    }
  }
  for (auto id : {ActionId::WindowsLayoutReading, ActionId::WindowsLayoutTypes,
                  ActionId::WindowsLayoutCompare}) {
    auto *item = actions_.action(id);
    item->setCheckable(true);
    item->setChecked(item->objectName() == workspaceKey_);
  }

  const auto layouts = readLayouts(layoutPath());
  const bool saved = layouts && !layouts->isEmpty();
  rename->menuAction()->setVisible(saved);
  remove->menuAction()->setVisible(saved);
  before->setVisible(saved || !layouts);
  if (!layouts) {
    auto *notice = new QAction(tr("Cannot read saved layouts."), menu);
    notice->setProperty("workspace", true);
    notice->setEnabled(false);
    menu->insertAction(before, notice);
    return;
  }

  const auto glyph = icon(QStringLiteral("window_list"));
  for (auto it = layouts->begin(); it != layouts->end(); ++it) {
    const QString name = it.key();
    const QString full = singleLineDisplayText(name).replace(QLatin1Char('\t'),
                                                             QLatin1Char(' '));
    auto label = menu->fontMetrics().elidedText(
        full, Qt::ElideMiddle, ::neverd::limits::gui_config::kMenuLabelWidth);
    const bool elided = label != full;
    label.replace(QLatin1Char('&'), QStringLiteral("&&"));
    const auto makeItem = [&](QMenu *parent) {
      auto *item = new QAction(glyph, label, parent);
      item->setData(name);
      if (elided)
        item->setToolTip(Qt::convertFromPlainText(full));
      item->setStatusTip(full);
      parent->insertAction(parent == menu ? before : nullptr, item);
      return item;
    };
    auto *item = makeItem(menu);
    item->setProperty("workspace", true);
    item->setCheckable(true);
    item->setChecked(workspaceKey_ == savedKey(name));
    connect(item, &QAction::triggered, this,
            [this, name, panes = it.value().toObject()] {
              restoreWorkspace(
                  {QJsonDocument(panes).toJson(QJsonDocument::Compact),
                   savedKey(name),
                   {}});
            });
    connect(makeItem(rename), &QAction::triggered, this,
            [this, name] { saveWorkspaceAs(name); });
    connect(makeItem(remove), &QAction::triggered, this,
            [this, name] { deleteWorkspace(name); });
  }
}

void MainWindow::saveWorkspaceAs(const QString &rename) {
  const auto title =
      rename.isEmpty() ? tr("Save layout")
                       : actions_.menu(QStringLiteral("LayoutRename"))->title();
  const auto prompt =
      rename.isEmpty()
          ? CommandPrompt{title, tr("Layout name:"), QStringLiteral("save"),
                          tr("Save"), tr("Pane arrangement only")}
          : CommandPrompt{title,
                          tr("New name:"),
                          QStringLiteral("rename"),
                          tr("Rename"),
                          {},
                          true};
  const auto name = commandInput(commandWindow(), prompt, rename).trimmed();
  if (name.isEmpty() || name == rename)
    return;
  auto layouts = readLayouts(layoutPath());
  if (!layouts || (!rename.isEmpty() && !layouts->contains(rename))) {
    QMessageBox::warning(commandWindow(), title,
                         tr("Cannot read saved layouts."));
    return;
  }
  if (layouts->contains(name)) {
    if (!rename.isEmpty()) {
      QMessageBox::warning(commandWindow(), title,
                           tr("A layout with this name already exists."));
      return;
    }
    if (!confirmLayoutChange(commandWindow(), title,
                             tr("Replace layout “%1”?").arg(name)))
      return;
  }
  if (rename.isEmpty()) {
    layouts->insert(name,
                    QJsonDocument::fromJson(currentWorkspace().panes).object());
  } else {
    // Rename the saved snapshot, not whatever is on screen now.
    layouts->insert(name, layouts->take(rename));
  }
  if (!writeLayouts(layoutPath(), *layouts)) {
    QMessageBox::warning(commandWindow(), title, tr("Could not save layouts."));
    return;
  }
  if (rename.isEmpty() || workspaceKey_ == savedKey(rename))
    workspaceKey_ = savedKey(name);
  if (!rename.isEmpty() && previousWorkspace_.key == savedKey(rename))
    previousWorkspace_.key = savedKey(name);
}

void MainWindow::deleteWorkspace(const QString &name) {
  const auto title = actions_.menu(QStringLiteral("LayoutDelete"))->title();
  if (!confirmLayoutChange(commandWindow(), title,
                           tr("Delete layout “%1”?").arg(name)))
    return;
  auto layouts = readLayouts(layoutPath());
  if (!layouts) {
    QMessageBox::warning(commandWindow(), title,
                         tr("Cannot read saved layouts."));
    return;
  }
  layouts->remove(name);
  if (!writeLayouts(layoutPath(), *layouts)) {
    QMessageBox::warning(commandWindow(), title, tr("Could not save layouts."));
    return;
  }
  if (workspaceKey_ == savedKey(name))
    workspaceKey_.clear();
  if (previousWorkspace_.key == savedKey(name))
    previousWorkspace_.key.clear();
}
} // namespace neverd::gui
