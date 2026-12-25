//===- ChatPrompts.h - File and conversation instructions -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Local preferences for the file and the selected workbench conversation.
/// Never read back or edit the standalone application's global prompt.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATPROMPTS_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATPROMPTS_H

#include "ChatStyle.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QPushButton;
class QToolButton;

namespace neverd::gui::pluginui {

class ComposerField;

class ChatPrompts final : public QWidget {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::pluginui::ChatPrompts)

public:
  using Apply = std::function<void(const QJsonObject &, const QJsonObject &)>;
  ChatPrompts(const AppearanceContext *appearance, Apply apply,
              std::function<void()> cancel, QWidget *parent);
  void open(const QJsonObject &settings, const QString &targetName);
  void reportError(const QString &error);
  void focusField();
  void save();
  void retranslate();
  void refreshIcons();

private:
  void resizeEvent(QResizeEvent *event) override;
  void updateTarget();
  void select(bool file);
  void edited();

  Colors Color;
  QLabel *Title;
  QLabel *TargetIcon;
  QLabel *Target;
  QString TargetName;
  QLabel *Hint;
  QToolButton *Reset;
  QPushButton *File;
  QPushButton *Chat;
  ComposerField *Field;
  QCheckBox *Replace;
  QPushButton *Cancel;
  QPushButton *Save;
  QJsonObject Original;
  QJsonObject Layers;
  QString Scope;
};

} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATPROMPTS_H
