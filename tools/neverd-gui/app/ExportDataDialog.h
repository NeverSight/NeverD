//===- ExportDataDialog.h - Selected byte export ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Export a checked byte range from the current worker session.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_EXPORTDATADIALOG_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_EXPORTDATADIALOG_H

#include "Address.h"
#include "WrappingDialog.h"

#include <QByteArray>
#include <QTimer>
#include <functional>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace neverd::gui {
class IconLabel;
class Session;

class ExportDataDialog final : public WrappingDialog {
  Q_OBJECT
public:
  ExportDataDialog(Session &session, Address first, Address last,
                   QWidget *parent = nullptr);
  /// Writes only a completely read range, atomically replacing the target.
  bool saveToFile(const QString &path);

private:
  enum class RangeError { None, First, Last, Both };
  void scheduleRead();
  void readRange();
  void readNext();
  void fail(std::function<QString()> message,
            RangeError error = RangeError::None);
  bool event(QEvent *event) override;
  void alignLabels();
  void updatePreview();
  void setStatus(std::function<QString()> text, const QString &glyph,
                 const QString &tone = {});
  void updateStatusText();
  QByteArray formatted(const QByteArray &data) const;

  Session &SessionRef;
  QFormLayout *Form;
  QLineEdit *Start, *End;
  QLabel *StartLabel, *EndLabel, *FormatLabel;
  QComboBox *Format;
  QPlainTextEdit *Preview;
  IconLabel *StatusIcon;
  QLabel *Status;
  std::function<QString()> StatusText;
  RangeError Invalid = RangeError::None;
  QPushButton *Copy, *Save;
  QTimer Debounce;
  QByteArray Data;
  Address First = 0;
  qsizetype Size = 0;
  quint64 Serial = 0, Epoch = 0;
  QString Revision;
  bool Ready = false;
};
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_EXPORTDATADIALOG_H
