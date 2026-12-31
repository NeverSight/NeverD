#pragma once

#include "Session.h"
#include "WrappingDialog.h"

#include <QJsonArray>
#include <QJsonObject>
#include <optional>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTreeWidget;

namespace neverd::gui {
class IconLabel;

/// "Load a new file": how to load a binary NeverD keeps no project for yet,
/// laid out as IDA's dialog.  The rows come from the worker's identify
/// operation; a row NeverD cannot load is listed, greyed, with its reason.
/// The binary file row reads the file as the processor and at the address
/// the user names.
class LoadFileDialog final : public WrappingDialog {
  Q_OBJECT
public:
  LoadFileDialog(const QString &path, const QJsonArray &rows,
                 QWidget *parent = nullptr);
  /// Index of the selected loadable row, or -1 when none is selected.
  int row() const;
  LoadOptions options() const;
  /// Whether the status line shows the analysis indicator.
  bool indicator() const;
  void setIndicator(bool shown);
  /// The processor a binary file is read as until the user picks another,
  /// such as the one picked last time; none at first.
  void setBinaryProcessor(const QString &processor);
  /// Start from the way the open file was loaded, its load_options: the
  /// loader, and a binary file's processor, placement and platform where
  /// they were chosen rather than read from the bytes.
  void setOptions(const QJsonObject &load, bool analysis, bool debugInfo);

private:
  void select();
  /// Whether the chosen row reads the file as a binary file.
  bool binary() const;
  /// The binary file's processor, as the list's chosen item names it.
  QString chosenProcessor() const;
  /// What a hexadecimal field holds; none when it holds no number, and
  /// \p empty when it is empty.
  static std::optional<quint64> number(const QLineEdit *field,
                                       std::optional<quint64> empty = {});
  /// What the chosen binary file row's bytes show of the processor they
  /// hold code for, as the note puts it; empty for a row that reads a header.
  QString identification() const;
  /// Enable OK and explain what keeps it disabled.
  void update();
  void showNote(QString note, QLineEdit *invalid, bool unavailable);
  QJsonArray rows_;
  QListWidget *loaders_;
  QLabel *processorHeading_, *processorSummary_;
  QFormLayout *placement_;
  QTreeWidget *processors_;
  QLineEdit *base_, *offset_, *size_, *entry_, *armModes_, *configuration_;
  QComboBox *platform_;
  QLabel *note_;
  IconLabel *noteIcon_;
  QLineEdit *invalidField_ = nullptr;
  QCheckBox *analysis_, *indicator_, *debugInfo_;
  QPushButton *ok_;
  QString binaryProcessor_;
  // The raw loader's inferred alignment and entry have no meaning to a
  // plugin. Preserve both sets of edits while switching loader rows.
  bool pluginPlacement_ = false;
  QString alternateOffset_ = QStringLiteral("0x0"), alternateEntry_;
  /// The processor the engine reads the bytes as unasked, which the user
  /// keeps by not choosing another.
  QString detectedProcessor_;
};

} // namespace neverd::gui
