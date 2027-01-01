#pragma once

#include "Address.h"

#include <QString>
#include <QTimer>
#include <QWidget>
#include <optional>

namespace neverd::gui {

enum class AddressClass : int;
class AddressSpace;
class Session;

/// The navigation band: the whole address space as colored address classes
/// (functions, library code, data, unexplored bytes, externals), the current
/// position, and a legend.  Clicking or dragging navigates.
class NavigationBand final : public QWidget {
  Q_OBJECT
public:
  NavigationBand(Session &session, AddressSpace &space,
                 QWidget *parent = nullptr);

  void setCurrent(std::optional<Address> address);
  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

signals:
  void navigateRequested(neverd::gui::Address address);
  /// The address-space map was refreshed.
  void spaceChanged();

protected:
  void paintEvent(QPaintEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  bool event(QEvent *event) override;

private:
  struct Location {
    QString prefix;
    QString digits;
  };

  void requestOverview();
  void setHover(std::optional<int> x,
                std::optional<AddressClass> legend = std::nullopt);
  Location location(Address address) const;
  QRect trackRect() const;
  std::optional<Address> addressAtX(int x) const;
  Session &session_;
  AddressSpace &space_;
  QByteArray classes_;
  std::optional<Address> current_;
  std::optional<int> hoverX_;
  std::optional<AddressClass> hoverLegend_;
  QTimer refresh_;
  quint64 serial_ = 0;
};

} // namespace neverd::gui
