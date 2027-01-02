#include "ChooserView.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "AddressSpace.h"
#include "AnalysisProgress.h"
#include "BidiText.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "EmptyState.h"
#include "FilterExcerpt.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "KeepTranslated.h"
#include "Language.h"
#include "ModelessDialog.h"
#include "ReportTable.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "ShortcutHint.h"
#include "ShrinkableRow.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTextBrowser>
#include <QTextDocument>
#include <QToolButton>
#include <QToolTip>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace neverd::gui {
namespace {

struct ChooserSpec {
  const char *operation;
  const char *title;
  const char *icon;
  bool filterable;
  bool requested;
};
constexpr ChooserSpec Specs[] = {
#define NEVERD_CHOOSER(Id, Operation, Title, Icon, Filterable, Requested)      \
  {Operation, Title, Icon, Filterable, Requested},
#include "Choosers.def"
};

/// The digit widths a column of \p format starts at (ChooserFormats.def).
/// Addresses and hex values print in the code font, at the list's size.
bool codeFormat(ChooserModel::Format format) {
  return format == ChooserModel::Format::Address ||
         format == ChooserModel::Format::Hex ||
         format == ChooserModel::Format::SegmentAddress;
}

/// Center short types with their headings so a letter like C cannot
/// read as another digit of a neighboring address or length.
QVariant columnAlignment(ChooserModel::Format format) {
  if (format == ChooserModel::Format::Encoding ||
      format == ChooserModel::Format::Letter)
    return int(Qt::AlignCenter);
  if (format == ChooserModel::Format::Hex ||
      format == ChooserModel::Format::Decimal)
    return int(Qt::AlignRight | Qt::AlignVCenter);
  return {};
}

/// Whether a column holds code's own text: names, addresses, numbers and the
/// characters of strings. These read from left to right in every interface
/// language, where the other columns hold words that follow the interface.
bool leftToRightFormat(ChooserModel::Format format) {
  switch (format) {
  case ChooserModel::Format::Encoding:
  case ChooserModel::Format::Literal:
  case ChooserModel::Format::Name:
  case ChooserModel::Format::Address:
  case ChooserModel::Format::SegmentAddress:
  case ChooserModel::Format::SegmentOf:
  case ChooserModel::Format::Hex:
  case ChooserModel::Format::Decimal:
    return true;
  case ChooserModel::Format::Text:
  case ChooserModel::Format::FlagRead:
  case ChooserModel::Format::FlagWrite:
  case ChooserModel::Format::FlagExecute:
  case ChooserModel::Format::Direction:
  case ChooserModel::Format::Letter:
    return false;
  }
  return false;
}

int columnChars(ChooserModel::Format format) {
  switch (format) {
#define NEVERD_CHOOSER_FORMAT(Id, Columns)                                     \
  case ChooserModel::Format::Id:                                               \
    return Columns;
#include "ChooserFormats.def"
  }
  return 1;
}

/// The columns after a function's name, by their formats, in the order a
/// narrow list of functions keeps them: where a function starts, then how long
/// it is, then the segment it is in. The last of them is the first to go.
constexpr ChooserModel::Format FunctionColumnsKept[] = {
    ChooserModel::Format::Address, ChooserModel::Format::Hex,
    ChooserModel::Format::SegmentOf};

struct ColumnSpec {
  ChooserKind chooser;
  const char *field;
  const char *title;
  ChooserModel::Format format;
  const char *sortField;
};
constexpr ColumnSpec ColumnSpecs[] = {
#define NEVERD_CHOOSER_COLUMN(Chooser, Field, Title, Kind, SortField)          \
  {ChooserKind::Chooser, Field, Title, ChooserModel::Format::Kind, SortField},
#include "Choosers.def"
};

QVector<ChooserModel::Column> columnsOf(ChooserKind kind) {
  QVector<ChooserModel::Column> columns;
  for (const auto &spec : ColumnSpecs)
    if (spec.chooser == kind)
      columns.append({QString::fromLatin1(spec.field), spec.title, spec.format,
                      QString::fromLatin1(spec.sortField)});
  return columns;
}

enum class ReferenceDirection { Up, Down, Unspecified };

ReferenceDirection referenceDirection(const QJsonObject &row) {
  const auto from = addressValue(row.value("from"));
  const auto to = addressValue(row.value("to"));
  if (!from || !to || *from == *to)
    return ReferenceDirection::Unspecified;
  return *from < *to ? ReferenceDirection::Up : ReferenceDirection::Down;
}

// Names receives the kind directly. Apply the same priority in Functions
// for a thunk which also has a library match.
QString symbolKind(ChooserKind list, const QJsonObject &row) {
  if (list == ChooserKind::Names)
    return row.value("kind").toString();
  if (list != ChooserKind::Functions)
    return {};
  if (row.value("thunk").toBool())
    return QStringLiteral("thunk");
  if (row.value("library").toBool() ||
      row.value("display_origin").toString() == QLatin1String("recognition"))
    return QStringLiteral("library");
  return QStringLiteral("function");
}

QString flagLetter(const QString &flags, int index, QChar letter) {
  return index < flags.size() && flags.at(index) == letter
             ? QString(letter)
             : QStringLiteral(".");
}
} // namespace

ChooserModel::ChooserModel(Session &session, const AddressSpace &space,
                           ChooserKind kind, QObject *parent)
    : QAbstractTableModel(parent), session_(session), space_(space),
      kind_(kind),
      operation_(QString::fromLatin1(Specs[static_cast<int>(kind)].operation)),
      columns_(columnsOf(kind)) {
  connect(&session_.queries(), &QueryService::queryProgress, this,
          [this](quint64 id, const QJsonObject &payload) {
            if (pageRequests_.values().contains(id))
              emit progressChanged(payload);
          });
  connect(&session_.queries(), &QueryService::pendingChanged, this,
          &ChooserModel::loadingChanged, Qt::QueuedConnection);
  connect(&session_, &Session::revisionChanged, this,
          [this, epoch = session_.epoch()]() mutable {
            const bool sameProject = epoch == session_.epoch();
            epoch = session_.epoch();
            // Source presentation changes neither rows nor their order.
            if (session_.queries().sourceDisplayOnly())
              return;
            // Edits invalidate engine answers, not the visible inventory.
            // Stage fresh pages and publish only actual changes, just as for
            // background discovery. A different project discards old rows.
            if (sameProject && (kind_ == ChooserKind::Functions ||
                                kind_ == ChooserKind::Names))
              refreshFunctions();
            else
              reload();
          });
  // The open reply changes the revision before Session clears opening_.
  // Reload then clears the old rows, but only opened() can request new ones.
  connect(&session_, &Session::opened, this, &ChooserModel::reload);
  connect(&session_, &Session::unloaded, this, &ChooserModel::reload);
  connect(&session_, &Session::readsCancelled, this, [this] {
    if (loading() || locationDone_)
      cancelLoading();
  });
  if (kind_ == ChooserKind::Functions || kind_ == ChooserKind::Names)
    connect(&session_, &Session::functionsChanged, this,
            &ChooserModel::refreshFunctions);
}

QString ChooserModel::title() const {
  return QCoreApplication::translate("Choosers",
                                     Specs[static_cast<int>(kind_)].title);
}
QString ChooserModel::iconName() const {
  return QString::fromLatin1(Specs[static_cast<int>(kind_)].icon);
}
bool ChooserModel::filterable() const {
  return Specs[static_cast<int>(kind_)].filterable;
}

bool ChooserModel::hasSortColumn() const {
  return std::any_of(columns_.cbegin(), columns_.cend(),
                     [](const Column &c) { return !c.sortField.isEmpty(); });
}

void ChooserModel::setFilter(const QString &filter) {
  if (filter == filter_ && !cancelled_)
    return;
  filter_ = filter;
  reload();
}

void ChooserModel::setRequest(const QJsonObject &payload) {
  request_ = payload;
  reload();
}

void ChooserModel::setLocalRows(const QJsonArray &rows) {
  beginResetModel();
  localRows_ = true;
  local_ = rows;
  total_ = int(rows.size());
  endResetModel();
  emit totalChanged(total_);
}

QueryService &ChooserModel::queryService() const {
  return AnalysisService::handles(operation_)
             ? session_.analysisQueries({}, const_cast<ChooserModel *>(this))
             : session_.queries();
}

void ChooserModel::addressSpaceChanged() {
  const int rows = rowCount();
  for (int column = 0; column < columnCount(); ++column)
    if (rows && (columns_.at(column).format == Format::SegmentOf ||
                 columns_.at(column).format == Format::SegmentAddress))
      emit dataChanged(index(0, column), index(rows - 1, column),
                       {Qt::DisplayRole});
}

void ChooserModel::reload() {
  cancelled_ = false;
  refresh_.reset();
  ++locationSerial_;
  finishLocation(std::nullopt,
                 tr("The table changed before the address was selected."));
  if (localRows_) {
    // Local query results belong to one open project, just like worker pages.
    if (!session_.loaded())
      setLocalRows({});
    return;
  }
  ++serial_;
  // Old filters, sorts and revisions no longer need their queued pages.
  queryService().unsubscribeOwner(this);
  beginResetModel();
  pages_.clear();
  pageOrder_.clear();
  pageRequests_.clear();
  requestOrder_.clear();
  total_ = 0;
  endResetModel();
  emit totalChanged(total_);
  // A list of search results or references waits for its request.
  firstPageDeferred_ =
      session_.loaded() && !operation_.isEmpty() &&
      (!Specs[static_cast<int>(kind_)].requested || !request_.isEmpty());
  setPageVisible(pageVisible_);
  emit loadingChanged();
}

void ChooserModel::setPageVisible(bool visible) {
  pageVisible_ = visible;
  if (visible && std::exchange(firstPageDeferred_, false))
    requestPage(0);
}

void ChooserModel::cancelLoading() {
  firstPageDeferred_ = false;
  ++serial_;
  ++locationSerial_;
  cancelled_ = true;
  queryService().unsubscribeOwner(this);
  refresh_.reset();
  pageRequests_.clear();
  requestOrder_.clear();
  finishLocation(std::nullopt, tr("Search cancelled"));
  emit loadingChanged();
}

void ChooserModel::refreshFunctions() {
  // Discovery must not restart a search the user explicitly stopped. Resume
  // stages the current inventory before publishing any newly requested page.
  if (cancelled_)
    return;
  if (!session_.loaded() || localRows_ || pages_.isEmpty()) {
    reload();
    return;
  }
  ++serial_;
  ++locationSerial_;
  finishLocation(std::nullopt,
                 tr("The table changed before the address was selected."));
  queryService().unsubscribeOwner(this);
  refresh_.emplace(Refresh{});
  // Include the viewport's outstanding pages first. Keep the staging set
  // within the same page allowance as the ordinary cache.
  for (const int page : requestOrder_)
    refresh_->pending.append(page);
  for (const int page : pageOrder_)
    if (!refresh_->pending.contains(page) &&
        refresh_->pending.size() <
            ::neverd::limits::gui::kChooserViewMaxCachedPages)
      refresh_->pending.append(page);
  pageRequests_.clear();
  requestOrder_.clear();
  refreshNextPage(serial_);
}

void ChooserModel::resumeLoading() {
  if (!std::exchange(cancelled_, false))
    return;
  if (kind_ == ChooserKind::Functions || kind_ == ChooserKind::Names)
    refreshFunctions();
  else if (pages_.isEmpty())
    reload();
  emit loadingChanged();
}

void ChooserModel::refreshNextPage(quint64 serial) {
  if (serial != serial_ || !refresh_)
    return;
  if (refresh_->pending.isEmpty()) {
    publishFunctionRefresh(serial);
    return;
  }
  const int page = refresh_->pending.takeFirst();
  session_.read(
      operation_, pagePayload(page), this,
      [this, serial, page](const QJsonObject &payload) {
        if (serial != serial_ || !refresh_)
          return;
        const int total = payload.value("total").toInt(-1);
        if (total < 0 || (refresh_->total >= 0 && refresh_->total != total)) {
          // A later discovery notification will retry. Retain the old pages
          // rather than combine different inventories or loop on cached reads.
          refresh_.reset();
          emit failed(tr("Functions changed while refreshing the table."));
          return;
        }
        refresh_->total = total;
        refresh_->pages.insert(page, payload.value("items").toArray());
        refreshNextPage(serial);
      },
      [this, serial](const QString &, const QString &message) {
        if (serial != serial_)
          return;
        refresh_.reset();
        emit failed(workerDiagnostic(operation_, message));
      });
}

void ChooserModel::publishFunctionRefresh(quint64 serial) {
  const int total = refresh_->total;
  if (total == total_ && refresh_->pages == pages_) {
    refresh_.reset();
    emit loadingChanged();
    return;
  }
  QHash<Address, int> positions;
  for (auto it = refresh_->pages.cbegin(); it != refresh_->pages.cend(); ++it)
    for (int i = 0; i < it->size(); ++i)
      if (const auto address = itemAddress(it->at(i).toObject()))
        positions.insert(
            *address,
            it.key() * ::neverd::limits::gui::kChooserViewPageSize + i);
  // Selection models materialize their persistent indexes on this signal.
  // Balance the unchanged layout before doing any asynchronous address lookup;
  // filters, navigation and user selection remain available during that read.
  emit layoutAboutToBeChanged();
  if (serial != serial_ || !refresh_) {
    emit layoutChanged();
    return;
  }
  QSet<Address> selected;
  std::optional<Address> unresolved;
  for (const auto &index : persistentIndexList())
    if (const auto address = addressAt(index.row())) {
      selected.insert(*address);
      if (!positions.contains(*address) &&
          !refresh_->missing.contains(*address))
        unresolved = address;
    }
  emit layoutChanged();
  if (serial != serial_ || !refresh_)
    return;
  if (unresolved && total >= total_) {
    seekRefreshAddress(serial, *unresolved, selected);
    return;
  }
  auto replacement = std::move(*refresh_);
  refresh_.reset();
  if (total < total_) {
    beginResetModel();
    total_ = total;
    pages_ = std::move(replacement.pages);
    endResetModel();
  } else {
    if (total > total_) {
      beginInsertRows({}, total_, total - 1);
      total_ = total;
      endInsertRows();
    }
    emit layoutAboutToBeChanged();
    if (serial != serial_) {
      emit layoutChanged();
      return;
    }
    const auto before = persistentIndexList();
    QModelIndexList after;
    for (const auto &old : before) {
      const auto address = addressAt(old.row());
      const auto at =
          address ? positions.constFind(*address) : positions.cend();
      after.append(at != positions.cend() ? index(*at, old.column())
                                          : QModelIndex());
    }
    pages_ = std::move(replacement.pages);
    changePersistentIndexList(before, after);
    emit layoutChanged();
  }
  pageOrder_.clear();
  for (auto it = pages_.cbegin(); it != pages_.cend(); ++it)
    pageOrder_.push_front(it.key());
  emit totalChanged(total_);
}

void ChooserModel::seekRefreshAddress(quint64 serial, Address address,
                                      const QSet<Address> &selected) {
  if (refresh_->lookups++ >=
      ::neverd::limits::gui::kChooserViewMaxRefreshLookups) {
    refresh_.reset();
    emit failed(tr("Too many selection changes while refreshing the table."));
    return;
  }
  auto payload = pagePayload(0);
  payload["seek_address"] = hexAddress(address);
  session_.read(
      operation_, payload, this,
      [this, serial, address, selected](const QJsonObject &result) {
        if (serial != serial_ || !refresh_)
          return;
        const int offset = result.value("offset").toInt(-1);
        const int row = result.value("selected_index").toInt(-1);
        const auto items = result.value("items").toArray();
        if (result.value("total").toInt(-1) != refresh_->total || offset < 0 ||
            offset % ::neverd::limits::gui::kChooserViewPageSize != 0 ||
            row < offset || row >= refresh_->total ||
            row - offset >= items.size() ||
            addressValue(result.value("selected_address")) != address ||
            itemAddress(items[row - offset].toObject()) != address) {
          refresh_.reset();
          emit failed(tr("Functions changed while refreshing the table."));
          return;
        }
        const int page = offset / ::neverd::limits::gui::kChooserViewPageSize;
        if (!refresh_->pages.contains(page) &&
            refresh_->pages.size() >=
                ::neverd::limits::gui::kChooserViewMaxCachedPages) {
          // Keep selected destinations within the same cache allowance. An
          // unselected old page can be fetched normally if it becomes visible.
          auto discard = refresh_->pages.end();
          for (auto it = pageOrder_.crbegin(); it != pageOrder_.crend(); ++it) {
            auto candidate = refresh_->pages.find(*it);
            if (candidate != refresh_->pages.end() &&
                std::none_of(candidate->cbegin(), candidate->cend(),
                             [&](const auto &item) {
                               const auto at = itemAddress(item.toObject());
                               return at && selected.contains(*at);
                             })) {
              discard = candidate;
              break;
            }
          }
          if (discard == refresh_->pages.end()) {
            refresh_.reset();
            emit failed(tr("Selected functions exceed the table page budget."));
            return;
          }
          refresh_->pages.erase(discard);
        }
        refresh_->pages.insert(page, items);
        publishFunctionRefresh(serial);
      },
      [this, serial, address](const QString &code, const QString &message) {
        if (serial != serial_ || !refresh_)
          return;
        if (code == QLatin1String("not_found")) {
          refresh_->missing.insert(address);
          publishFunctionRefresh(serial);
        } else {
          refresh_.reset();
          emit failed(workerDiagnostic(operation_, message));
        }
      });
}

void ChooserModel::requestPage(int page) const {
  if (cancelled_ || refresh_ || pageRequests_.contains(page) ||
      !session_.loaded() || operation_.isEmpty())
    return;
  // Fast scrolling replaces older viewport requests instead of filling the
  // shared dispatcher. The latest pages leave room for other views and edits.
  while (int(requestOrder_.size()) >=
         ::neverd::limits::gui::kChooserViewMaxPendingPages) {
    const int oldPage = requestOrder_.back();
    requestOrder_.pop_back();
    queryService().unsubscribe(pageRequests_.take(oldPage));
  }
  const QJsonObject payload = pagePayload(page);
  const quint64 serial = serial_;
  auto *self = const_cast<ChooserModel *>(this);
  const auto subscription = session_.read(
      operation_, payload, self,
      [self, page, serial](const QJsonObject &result) {
        self->accept(page, serial, result);
      },
      [self, page, serial](const QString &code, const QString &message) {
        if (serial != self->serial_)
          return;
        self->pageRequests_.remove(page);
        self->requestOrder_.remove(page);
        emit self->failed(code == QLatin1String("analysis_pending")
                              ? tr("References are still being indexed…")
                              : workerDiagnostic(self->operation_, message));
        emit self->loadingChanged();
      });
  pageRequests_.insert(page, subscription);
  requestOrder_.push_front(page);
  emit self->loadingChanged();
}

QJsonObject ChooserModel::pagePayload(int page) const {
  QJsonObject payload = request_;
  payload["offset"] = page * ::neverd::limits::gui::kChooserViewPageSize;
  payload["limit"] = ::neverd::limits::gui::kChooserViewPageSize;
  // Length order can start with multi-megabyte literals. The table needs a
  // preview; filtering and sorting still use the complete text in the worker.
  if (kind_ == ChooserKind::Strings)
    payload["text_limit"] =
        ::neverd::limits::gui::kChooserViewChooserModelRequestPageTextLimit;
  if (!filter_.isEmpty())
    payload["filter"] = filter_;
  if (!sortField_.isEmpty()) {
    payload["sort"] = sortField_;
    payload["descending"] = descending_;
  }
  return payload;
}

void ChooserModel::finishLocation(std::optional<int> row,
                                  const QString &error) {
  if (auto done = std::exchange(locationDone_, {}))
    done(row, error);
}

void ChooserModel::locateAddress(Address address, Located done) {
  finishLocation(std::nullopt,
                 tr("Another address selection took this one's place."));
  const auto request = ++locationSerial_;
  locationDone_ = std::move(done);
  if (localRows_) {
    for (int row = 0; row < local_.size(); ++row)
      if (addressAt(row) == address)
        return finishLocation(row);
    return finishLocation(std::nullopt);
  }
  for (auto page = pages_.cbegin(); page != pages_.cend(); ++page)
    for (int index = 0; index < page->size(); ++index) {
      const int row =
          page.key() * ::neverd::limits::gui::kChooserViewPageSize + index;
      if (addressAt(row) == address)
        return finishLocation(row);
    }
  QJsonObject payload = pagePayload(0);
  payload.insert(QStringLiteral("seek_address"), hexAddress(address));
  const quint64 serial = serial_;
  session_.read(
      operation_, payload, this,
      [this, serial, request, address](const QJsonObject &result) {
        if (serial != serial_ || request != locationSerial_)
          return;
        const auto selected = result.value("selected_index");
        const int offset = result.value("offset").toInt(-1);
        const int row = selected.toInt(-1);
        const auto items = result.value("items").toArray();
        const auto located = addressValue(result.value("selected_address"));
        if (!selected.isDouble() || row < offset || offset < 0 ||
            offset % ::neverd::limits::gui::kChooserViewPageSize != 0 ||
            row >= result.value("total").toInt() ||
            row - offset >= items.size() || !located ||
            itemAddress(items[row - offset].toObject()) != located ||
            (kind_ != ChooserKind::Segments && located != address)) {
          finishLocation(
              std::nullopt,
              tr("The worker did not locate the requested address."));
          return;
        }
        accept(offset / ::neverd::limits::gui::kChooserViewPageSize, serial,
               result);
        finishLocation(row);
      },
      [this, serial, request](const QString &, const QString &error) {
        if (serial == serial_ && request == locationSerial_)
          finishLocation(std::nullopt, error);
      });
}

void ChooserModel::accept(int page, quint64 serial,
                          const QJsonObject &payload) {
  if (serial != serial_)
    return;
  pageRequests_.remove(page);
  requestOrder_.remove(page);
  const auto items = payload.value("items").toArray();
  const int total =
      payload.contains("total")
          ? payload.value("total").toInt()
          : int(items.size()) +
                page * ::neverd::limits::gui::kChooserViewPageSize;
  pages_.insert(page, items);
  pageOrder_.remove(page);
  pageOrder_.push_front(page);
  while (int(pageOrder_.size()) >
         ::neverd::limits::gui::kChooserViewMaxCachedPages) {
    pages_.remove(pageOrder_.back());
    pageOrder_.pop_back();
  }
  if (total != total_) {
    if (total > total_) {
      beginInsertRows({}, total_, total - 1);
      total_ = total;
      endInsertRows();
    } else {
      beginResetModel();
      total_ = total;
      endResetModel();
    }
    emit totalChanged(total_);
  }
  const int first = page * ::neverd::limits::gui::kChooserViewPageSize;
  const int last =
      std::min(total_, first + ::neverd::limits::gui::kChooserViewPageSize) - 1;
  if (last >= first)
    emit dataChanged(index(first, 0), index(last, columnCount() - 1));
  emit loadingChanged();
}

QJsonObject ChooserModel::rowObject(int row) const {
  if (localRows_)
    return row >= 0 && row < local_.size() ? local_.at(row).toObject()
                                           : QJsonObject();
  const int page = row / ::neverd::limits::gui::kChooserViewPageSize;
  auto it = pages_.constFind(page);
  if (it == pages_.cend())
    return {};
  const int offset = row % ::neverd::limits::gui::kChooserViewPageSize;
  return offset < it->size() ? it->at(offset).toObject() : QJsonObject();
}

std::optional<Address> ChooserModel::addressAt(int row) const {
  return itemAddress(rowObject(row));
}

std::optional<Address>
ChooserModel::itemAddress(const QJsonObject &object) const {
  if (kind_ == ChooserKind::Segments)
    return addressValue(object.value("start"));
  return addressValue(object.value("address"));
}

std::optional<Address> ChooserModel::referenceAddressAt(int row) const {
  if (kind_ == ChooserKind::StringReferences ||
      kind_ == ChooserKind::ComputedStrings)
    return addressValue(rowObject(row).value("string_address"));
  return addressAt(row);
}

int ChooserModel::rowCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : total_;
}

int ChooserModel::columnCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : int(columns_.size());
}

QString ChooserModel::display(const QJsonObject &row,
                              const Column &column) const {
  const QJsonValue value = row.value(column.field);
  const int digits = session_.bitness() == 64 ? 16 : 8;
  switch (column.format) {
  case Format::Text:
  case Format::Encoding:
  case Format::Name:
  case Format::Letter:
    if (value.isDouble())
      return QString::number(value.toDouble(), 'f', 0);
    return value.toString();
  case Format::Literal: {
    QString text;
    for (const QChar c : value.toString()) {
      if (c == QLatin1Char('\n'))
        text += QStringLiteral("\\n");
      else if (c == QLatin1Char('\t'))
        text += QStringLiteral("\\t");
      else if (c == QLatin1Char('\r'))
        text += QStringLiteral("\\r");
      else if (c.unicode() < 0x20 || c.unicode() == 0x7f)
        text += QStringLiteral("\\x%1").arg(static_cast<uint>(c.unicode()), 2,
                                            16, QLatin1Char('0'));
      else
        text += c;
    }
    return text;
  }
  case Format::Address: {
    const auto address = addressValue(value);
    return address ? displayAddress(*address, digits) : QString();
  }
  case Format::SegmentAddress: {
    const auto address = addressValue(value);
    if (!address)
      return {};
    const auto *region = space_.regionOf(*address);
    return (region ? region->name : QStringLiteral("?")) + QLatin1Char(':') +
           displayAddress(*address, digits);
  }
  case Format::SegmentOf: {
    const auto address = addressValue(value);
    const auto *region = address ? space_.regionOf(*address) : nullptr;
    return region ? region->name : QString();
  }
  case Format::Hex: {
    // A function's size needs no leading zeros; the narrow column leaves
    // room for the name and the start.
    if (kind_ == ChooserKind::Functions && column.field == QLatin1String("size") &&
        value.isDouble())
      return displayAddress(static_cast<Address>(value.toDouble()), 1);
    if (value.isString())
      if (const auto parsed = addressValue(value))
        return displayAddress(*parsed, 8);
    return value.isDouble()
               ? displayAddress(static_cast<Address>(value.toDouble()), 8)
               : QString();
  }
  case Format::Decimal:
    return value.isDouble() ? QString::number(qint64(value.toDouble()))
                            : value.toString();
  case Format::FlagRead:
    return flagLetter(value.toString(), 0, QLatin1Char('R'));
  case Format::FlagWrite:
    return flagLetter(value.toString(), 1, QLatin1Char('W'));
  case Format::FlagExecute:
    return flagLetter(value.toString(), 2, QLatin1Char('X'));
  case Format::Direction: {
    const auto direction = referenceDirection(row);
    return direction == ReferenceDirection::Up     ? tr("Up")
           : direction == ReferenceDirection::Down ? tr("Down")
                                                   : QString();
  }
  }
  return {};
}

QIcon symbolRowIcon(const QString &kind) {
  if (kind == QLatin1String("library"))
    return icon(QStringLiteral("function_library"));
  if (kind == QLatin1String("thunk"))
    return icon(QStringLiteral("function_thunk"));
  if (kind == QLatin1String("import"))
    return rowIcon(QStringLiteral("imports"));
  if (kind == QLatin1String("function"))
    return rowIcon(QStringLiteral("functions"));
  if (kind == QLatin1String("string"))
    return rowIcon(QStringLiteral("string_item"));
  if (kind == QLatin1String("data"))
    return rowIcon(QStringLiteral("data_item"));
  return rowIcon(QStringLiteral("names"));
}

namespace {
/// A recurring icon is quiet; a library function, thunk or entry point
/// keeps its full tone among the ordinary rows.
QIcon itemIcon(const ChooserModel &list, const QJsonObject &row) {
  switch (list.kind()) {
  case ChooserKind::CrossReferences: {
    const auto direction = referenceDirection(row);
    if (direction == ReferenceDirection::Up)
      return rowIcon(QStringLiteral("up"));
    if (direction == ReferenceDirection::Down)
      return rowIcon(QStringLiteral("down"));
    break;
  }
  case ChooserKind::Functions:
  case ChooserKind::Names:
    return symbolRowIcon(symbolKind(list.kind(), row));
  case ChooserKind::Segments:
    return rowIcon(QStringLiteral("segment"));
  case ChooserKind::Strings:
  case ChooserKind::ComputedStrings:
    return rowIcon(QStringLiteral("string_item"));
  case ChooserKind::Exports:
    // An entry the loader names, such as the program's own, is no export.
    if (row.value("kind").toString() != QLatin1String("export"))
      return icon(QStringLiteral("entry"));
    break;
  default:
    break;
  }
  return rowIcon(list.iconName());
}
} // namespace

QString ChooserModel::cachedDisplayText(int row, int column) const {
  if (!localRows_ &&
      !pages_.contains(row / ::neverd::limits::gui::kChooserViewPageSize))
    return column == 0 ? QStringLiteral("…") : QString();
  return display(rowObject(row), columns_[column]);
}

QVariant ChooserModel::data(const QModelIndex &index, int role) const {
  if (!index.isValid() || index.column() >= columns_.size())
    return {};
  const int row = index.row();
  if (!localRows_ &&
      !pages_.contains(row / ::neverd::limits::gui::kChooserViewPageSize)) {
    if (role == Qt::DisplayRole) {
      // Fetch on demand; the visible rows decide which pages load.
      requestPage(row / ::neverd::limits::gui::kChooserViewPageSize);
      return cachedDisplayText(row, index.column());
    }
    return {};
  }
  const auto object = rowObject(row);
  const auto &column = columns_[index.column()];
  switch (role) {
  case Qt::DisplayRole:
    return display(object, column);
  case Qt::ToolTipRole:
    if (kind_ == ChooserKind::Functions) {
      const auto linkage = object.value("linkage_name").toString();
      if (!linkage.isEmpty() &&
          linkage != object.value("display_name").toString())
        return linkage;
    }
    return {};
  case Qt::DecorationRole:
    // Every list shows each row's icon in its first column.
    if (index.column() == 0)
      return itemIcon(*this, object);
    return {};
  case Qt::ForegroundRole:
    // Keep the kind on the symbol, not across every address and size.
    if (column.format == Format::Name &&
        symbolKind(kind_, object) == QLatin1String("library"))
      return Theme::instance().color(ColorRole::ListingLibraryName);
    if (codeFormat(column.format) || column.format == Format::Decimal ||
        column.format == Format::SegmentOf ||
        column.format == Format::Encoding || column.format == Format::Letter ||
        (kind_ == ChooserKind::Names && column.field == QLatin1String("kind")))
      return Theme::instance().color(ColorRole::ChooserMetadata);
    return {};
  case Qt::FontRole:
    if (codeFormat(column.format))
      return codeColumnFont();
    return {};
  case Qt::TextAlignmentRole:
    return columnAlignment(column.format);
  default:
    return {};
  }
}

QVariant ChooserModel::headerData(int section, Qt::Orientation orientation,
                                  int role) const {
  if (orientation != Qt::Horizontal || section >= columns_.size())
    return {};
  if (role == Qt::TextAlignmentRole)
    return columnAlignment(columns_[section].format);
  if (role != Qt::DisplayRole)
    return {};
  return QCoreApplication::translate("Choosers", columns_[section].title);
}

void ChooserModel::sort(int column, Qt::SortOrder order) {
  if (column < 0 || column >= columns_.size() ||
      columns_[column].sortField.isEmpty() || localRows_)
    return;
  sortField_ = columns_[column].sortField;
  descending_ = order == Qt::DescendingOrder;
  reload();
}

namespace {
/// A link or a quick filter must focus a visible cell. Only a string
/// list can hide the first column, and it always keeps the text.
QModelIndex rowAnchor(const QTreeView &table, int row) {
  const auto *model = table.model();
  return model->index(row,
                      table.isColumnHidden(0) ? model->columnCount() - 1 : 0);
}

/// Paints the rows as every list of the workbench does, with the text of the
/// code columns kept in its order in a right-to-left interface, where a name's
/// leading dot would otherwise move to its end (".text" would read "text.").
/// Only what is painted carries the mark for it: the model's text, which a
/// copy and a filter read, stays as it is.
///
/// A cell that cuts its text short also tells the whole of it in a tooltip, as
/// a narrow list of functions does with a long name, and after it whatever the
/// row says of itself (a function's linkage name).
class ChooserDelegate final : public QStyledItemDelegate {
public:
  ChooserDelegate(const ChooserModel &model, QTreeView *table,
                  QLineEdit *filter)
      : QStyledItemDelegate(table), model_(model), table_(table) {
    // The worker searches a single substring, including any interior spaces.
    // Retire old marks while its next page is still waiting for debounce.
    connect(filter, &QLineEdit::textChanged, this, [this](const QString &text) {
      const bool marked = matchesPage();
      const auto word = text.trimmed();
      words_.clear();
      if (!word.isEmpty())
        words_.append(word);
      if (marked || matchesPage())
        table_->viewport()->update();
    });
  }

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    using Format = ChooserModel::Format;
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    const auto format = model_.column(index.column()).format;
    const auto *style = table_->style();
    // Address and length columns keep their own alignment and elision.
    // Never shape a second copy of a cell that does not contain a hit.
    if (matchesPage() && (item.state & QStyle::State_Enabled) &&
        (format == Format::Name || format == Format::Literal ||
         format == Format::Text) &&
        item.text.contains(words_.front(), Qt::CaseInsensitive)) {
      const auto slot = cellTextRect(item, *table_);
      auto label = filterExcerpt(item.text, words_, QFontMetricsF(item.font),
                                 slot.width(), item.textElideMode);
      // Isolate after cutting so a suffix keeps both direction marks.
      if (leftToRightFormat(format))
        label = leftToRight(label);
      item.text.clear();
      style->drawControl(QStyle::CE_ItemViewItem, &item, painter, table_);
      const auto ink = item.state & QStyle::State_Selected
                           ? Theme::instance().chrome("ListSelectionText")
                           : item.palette.color(QPalette::Text);
      paintFiltered(*painter, slot, item.font, label, words_, ink,
                    item.direction);
      return;
    }
    if (leftToRightFormat(format))
      item.text = leftToRight(item.text);
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, table_);
  }

  bool helpEvent(QHelpEvent *event, QAbstractItemView *view,
                 const QStyleOptionViewItem &option,
                 const QModelIndex &index) override {
    if (event->type() == QEvent::ToolTip && index.isValid()) {
      QStyleOptionViewItem item(option);
      initStyleOption(&item, index);
      const QString &text = item.text;
      const bool clipped = QFontMetricsF(item.font).horizontalAdvance(text) >
                           cellTextRect(item, *table_).width();
      if (model_.column(index.column()).format ==
              ChooserModel::Format::Literal &&
          (clipped || table_->header()->hiddenSectionCount())) {
        // A split pane can leave just the string. Show its missing context
        // on demand, from the same cached row, never as markup.
        QStringList lines{leftToRight(text)};
        for (int i = 0; i < model_.columnCount(); ++i) {
          if (!table_->isColumnHidden(i))
            continue;
          const QString value = model_.cachedDisplayText(index.row(), i);
          if (!value.isEmpty())
            lines.append(model_.headerData(i, Qt::Horizontal, Qt::DisplayRole)
                             .toString() +
                         QStringLiteral(": ") + leftToRight(value));
        }
        QToolTip::showText(
            event->globalPos(),
            Qt::convertFromPlainText(lines.join(QLatin1Char('\n'))),
            view->viewport(), item.rect);
        return true;
      }
      const QString besides = index.data(Qt::ToolTipRole).toString();
      if (clipped || !besides.isEmpty()) {
        const auto tip = !clipped ? besides
                         : besides.isEmpty()
                             ? text
                             : text + QLatin1Char('\n') + besides;
        QToolTip::showText(
            event->globalPos(),
            Qt::mightBeRichText(tip) ? Qt::convertFromPlainText(tip) : tip,
            view->viewport(), item.rect);
        return true;
      }
    }
    return QStyledItemDelegate::helpEvent(event, view, option, index);
  }

protected:
  void initStyleOption(QStyleOptionViewItem *option,
                       const QModelIndex &index) const override {
    QStyledItemDelegate::initStyleOption(option, index);
    const auto format = model_.column(index.column()).format;
    // Keep a segment's name as well as the low digits. In a column of
    // plain addresses or hex lengths, elide the leading padding first.
    if (format == ChooserModel::Format::SegmentAddress)
      option->textElideMode = Qt::ElideMiddle;
    else if (format == ChooserModel::Format::Address ||
             format == ChooserModel::Format::Hex)
      option->textElideMode = Qt::ElideLeft;
    // Keep the string's icon with the text if its address has stood aside.
    if (format == ChooserModel::Format::Literal && table_->isColumnHidden(0)) {
      option->icon =
          index.siblingAtColumn(0).data(Qt::DecorationRole).value<QIcon>();
      if (!option->icon.isNull())
        option->features |= QStyleOptionViewItem::HasDecoration;
    }
  }

private:
  bool matchesPage() const {
    return !words_.isEmpty() && words_.front() == model_.filter();
  }

  const ChooserModel &model_;
  const QTreeView *table_;
  QStringList words_;
};
} // namespace

//===----------------------------------------------------------------------===//
// ChooserView
//===----------------------------------------------------------------------===//

ChooserView::ChooserView(Session &session, const AddressSpace &space,
                         ChooserKind kind, QWidget *parent, Filter filter)
    : QWidget(parent), session_(session),
      model_(new ChooserModel(session, space, kind, this)),
      table_(new QTreeView(this)),
      pinnedFilter_(filter == Filter::Pinned && model_->filterable()),
      filterRow_(new QWidget(this)), filter_(makeFilterEdit(filterRow_)),
      empty_(new EmptyStateLabel({}, icon(QStringLiteral("search_text")),
                                 table_->viewport())),
      status_(new QLabel(this)), progress_(new ProgressStrip(this)),
      cancel_(new QPushButton(tr("Cancel"), this)) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  if (kind == ChooserKind::ComputedStrings) {
    // The scan is what the view is for: it leads the row in the accent, and
    // what it has done stands beside it in the status lines' quieter color.
    // Conditions…, which acts on the chosen row, stands apart at the end.
    // The row keeps the views' inset and its groups a step apart, so no
    // button touches the tabs, the headings or another button.
    auto *bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("computedStringsBar"));
    auto *controls = new QGridLayout(bar);
    const auto margins =
        ::neverd::limits::gui_config::kChooserViewCommandRowMargins;
    controls->setContentsMargins(margins);
    controls->setHorizontalSpacing(
        ::neverd::limits::gui_config::kChooserViewCommandGroupSpacing);
    controls->setVerticalSpacing(margins.top());
    controls->setColumnStretch(1, 1);
    scanButton_ = new QPushButton(tr("Scan all functions"), bar);
    scanButton_->setObjectName(QStringLiteral("computedStringsScan"));
    showAsMainAction(*scanButton_);
    scanStatus_ =
        new QLabel(tr("Conditional text computed by instructions"), bar);
    scanStatus_->setObjectName(QStringLiteral("computedStringsStatus"));
    scanStatus_->setProperty("statusLine", true);
    scanStatus_->setTextFormat(Qt::PlainText);
    scanStatus_->setWordWrap(true);
    detailsButton_ = new QPushButton(tr("Conditions…"), bar);
    detailsButton_->setObjectName(QStringLiteral("computedStringsDetails"));
    detailsButton_->setEnabled(false);
    controls->addWidget(scanButton_, 0, 0);
    controls->addWidget(scanStatus_, 0, 1);
    controls->addWidget(detailsButton_, 0, 2);
    bar->installEventFilter(this);
    layout->addWidget(bar);
    connect(scanButton_, &QPushButton::clicked, this, [this] {
      scanning_ = !scanning_;
      scanButton_->setText(scanning_ ? tr("Pause") : tr("Continue"));
      if (scanning_)
        advanceComputedStrings();
      else if (scanInFlight_)
        scanStatus_->setText(tr("Pausing after the current function…"));
    });
    connect(detailsButton_, &QPushButton::clicked, this,
            &ChooserView::showComputedStringDetails);
    const auto resetScan = [this] {
      ++scanSerial_;
      scanning_ = scanInFlight_ = false;
      session_.cancelAnalysisReads(this);
      computedScan_ = {};
      model_->setRequest({});
      scanButton_->setText(tr("Scan all functions"));
      scanButton_->setEnabled(true);
      scanStatus_->setText(tr("Analysis changed; scan again"));
    };
    connect(&session_, &Session::revisionChanged, this, resetScan);
    connect(&session_, &Session::readsCancelled, this, resetScan);
    connect(&session_, &Session::unloaded, this, resetScan);
    connect(&session_, &Session::sourceRefined, this, [this, resetScan] {
      const bool resume = scanning_;
      resetScan();
      if (resume) {
        scanning_ = true;
        scanButton_->setText(tr("Pause"));
        advanceComputedStrings();
      }
    });
  }
  table_->setModel(model_);
  table_->setItemDelegate(new ChooserDelegate(*model_, table_, filter_));
  if (detailsButton_) {
    // Conditions… describes the chosen row: faint until one is chosen, and
    // again when new rows replace it (a reset chooses none and says nothing).
    const auto chosen = [this] {
      detailsButton_->setEnabled(table_->currentIndex().isValid());
    };
    connect(table_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, chosen);
    connect(model_, &QAbstractItemModel::modelReset, this, chosen);
    connect(model_, &QAbstractItemModel::rowsRemoved, this, chosen);
  }
  activateOnReturn(*table_);
  table_->setRootIsDecorated(false);
  table_->setUniformRowHeights(true);
  table_->setAllColumnsShowFocus(true);
  table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSortingEnabled(false);
  // Fixed-order lists have no sort operation. A clickable header would
  // still paint a chevron on click and reserve space for it in every cell.
  const bool sortable = model_->hasSortColumn();
  table_->header()->setSectionsClickable(sortable);
  table_->header()->setSortIndicatorShown(sortable);
  table_->header()->setSortIndicator(-1, Qt::AscendingOrder);
  table_->header()->setStretchLastSection(true);
  table_->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  table_->setIconSize(QSize(16, 16));
  // What an empty list says, in the quieter color of the status lines, above
  // the rows' area and out of the way of the pointer.
  empty_->setObjectName(QStringLiteral("chooserEmpty"));
  empty_->setProperty("emptyState", true);
  empty_->setAlignment(Qt::AlignCenter);
  empty_->setWordWrap(true);
  empty_->setAttribute(Qt::WA_TransparentForMouseEvents);
  empty_->hide();
  table_->installEventFilter(this);
  table_->viewport()->installEventFilter(this);
  table_->verticalScrollBar()->installEventFilter(this);
  layout->addWidget(table_, 1);
  filter_->setObjectName(QStringLiteral("chooserFilter"));
  filter_->installEventFilter(this);
  auto *filterRow = new QHBoxLayout(filterRow_);
  filterRow->addWidget(filter_);
  if (pinnedFilter_) {
    // A jump dialog is a picker: leave the query above the headings so
    // typing the first character does not move or cover a result.
    filterRow->setContentsMargins(
        0, 0, 0, ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing);
    layout->insertWidget(0, filterRow_);
  } else {
    filterRow->setContentsMargins(
        ::neverd::limits::gui_config::kChooserViewFilterMargins);
    filterRow_->hide();
    layout->addWidget(filterRow_);
  }
  progress_->setObjectName(QStringLiteral("chooserProgress"));
  progress_->setAccessibleName(tr("Search progress"));
  layout->addWidget(progress_);
  makeStatusLine(*status_);
  status_->setObjectName(QStringLiteral("chooserStatus"));
  // Cancel or Retry keeps a push button's face, trimmed to the status
  // line's height (statusAction in the style sheet) and the views' inset from
  // the line's end: at its full height it stood in the corner against the
  // filter above and moved the list as it came and went. The inset is a
  // trailing space, not a right margin, so it follows the button to the left
  // edge right to left.
  auto *statusLine = new QHBoxLayout;
  statusLine->setContentsMargins(0, 0, 0, 0);
  statusLine->setSpacing(
      ::neverd::limits::gui_config::kChooserViewCommandGroupSpacing);
  statusLine->addWidget(status_, 1);
  // Share the end of the status line with Cancel and Retry. A quick filter
  // should be discoverable without reserving a toolbar above every table.
  if (model_->filterable() && !pinnedFilter_) {
    filterToggle_ = new QToolButton(this);
    filterToggle_->setObjectName(QStringLiteral("chooserFilterToggle"));
    filterToggle_->setAutoRaise(true);
    filterToggle_->setCheckable(true);
    // Let the status text set the line height. A platform tool button can
    // otherwise be taller than Cancel, moving the rows on every keystroke.
    filterToggle_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Ignored);
    constexpr int glyph =
        ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize - 2;
    filterToggle_->setIconSize(QSize(glyph, glyph));
    filterToggle_->setMinimumWidth(
        ::neverd::limits::gui_config::kIconButtonFaceSize + 4);
    filterToggle_->setIcon(rowIcon(QStringLiteral("filter")));
    filterToggle_->setCursor(Qt::PointingHandCursor);
    statusLine->addWidget(filterToggle_);
    connect(filterToggle_, &QToolButton::clicked, this, [this](bool checked) {
      if (checked)
        focusFilter();
      else
        closeFilter();
    });
  }
  cancel_->setObjectName(QStringLiteral("chooserCancel"));
  cancel_->setProperty("statusAction", true);
  statusLine->addWidget(cancel_);
  statusLine->addSpacing(
      ::neverd::limits::gui_config::kChooserViewStatusActionInset);
  layout->addLayout(statusLine);
  statusTimer_.setInterval(::neverd::limits::gui::kChooserViewStatusIntervalMs);
  connect(&statusTimer_, &QTimer::timeout, this, &ChooserView::updateStatus);
  connect(cancel_, &QPushButton::clicked, this, [this] {
    if (model_->cancelled()) {
      resumeLoading();
      return;
    }
    filterTimer_.stop();
    model_->cancelLoading();
    error_ = tr("Search cancelled");
    updateStatus();
  });
  filterTimer_.setSingleShot(true);
  filterTimer_.setInterval(::neverd::limits::gui::kChooserViewFilterDebounceMs);
  connect(&filterTimer_, &QTimer::timeout, this, [this] {
    model_->setFilter(filter_->text().trimmed());
    updateStatus();
  });
  connect(filter_, &QLineEdit::textChanged, this, [this] {
    if (model_->loading())
      model_->cancelLoading();
    error_.clear();
    progressPayload_ = {};
    elapsed_.restart();
    filterTimer_.start();
    updateStatus();
  });
  connect(table_->header(), &QHeaderView::sectionClicked, this,
          [this](int section) {
            const auto order = table_->header()->sortIndicatorOrder();
            table_->header()->setSortIndicator(section, order);
            model_->sort(section, order);
          });
  connect(table_, &QTreeView::activated, this,
          [this](const QModelIndex &index) {
            if (const auto address = model_->addressAt(index.row()))
              emit activated(*address);
          });
  connect(table_->selectionModel(), &QItemSelectionModel::currentRowChanged,
          this, [this](const QModelIndex &current) {
            updateStatus();
            if (const auto address = model_->addressAt(current.row()))
              emit currentChanged(*address);
          });
  connect(model_, &ChooserModel::totalChanged, this,
          [this] { updateStatus(); });
  connect(model_, &ChooserModel::failed, this, [this](const QString &message) {
    error_ = message;
    updateStatus();
  });
  connect(model_, &ChooserModel::loadingChanged, this,
          &ChooserView::updateStatus);
  connect(model_, &ChooserModel::progressChanged, this,
          [this](const QJsonObject &payload) {
            progressPayload_ = payload;
            updateStatus();
          });
  // Size supporting columns by format and font, allowing for the row icon
  // in the first. The primary column initially takes the remaining space.
  const int textDigit =
      table_->fontMetrics().horizontalAdvance(QLatin1Char('0'));
  const int codeDigit =
      QFontMetrics(codeColumnFont()).horizontalAdvance(QLatin1Char('0'));
  const int cellPadding =
      2 *
      (style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, table_) + 1);
  const int iconRoom =
      style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, table_) +
      cellPadding;
  auto *header = table_->header();
  // Titles measure with the style sheet's padding.
  header->ensurePolished();
  const auto startWidth = [&](int column) {
    const auto format = model_->column(column).format;
    int width =
        columnChars(format) * (codeFormat(format) ? codeDigit : textDigit);
    // A translated direction can be wider than the heading, even before
    // adding the arrow. Size the two labels, not a page of results.
    if (format == ChooserModel::Format::Direction) {
      const auto metrics = table_->fontMetrics();
      width = std::max(
          {width,
           metrics.horizontalAdvance(ChooserModel::tr("Up")) + cellPadding,
           metrics.horizontalAdvance(ChooserModel::tr("Down")) + cellPadding});
    }
    if (kind == ChooserKind::Functions && column > 0 &&
        model_->column(column).field == QLatin1String("size"))
      width = 6 * codeDigit;
    return std::max(header->sectionSizeHint(column),
                    width + (column == 0 ? iconRoom : 0));
  };
  const int last = model_->columnCount() - 1;
  const int primary = kind == ChooserKind::Functions         ? 0
                      : kind == ChooserKind::CrossReferences ? last - 1
                                                             : last;
  if (kind == ChooserKind::CrossReferences) {
    // Let the final column shrink to its heading before scrolling.
    // The delegate elides the high digits; the footer keeps them all.
    referenceText_ = TableTextWidths{primary};
    referenceAddressWidth_ = startWidth(last);
  } else if (kind == ChooserKind::Functions) {
    primaryLeast_ =
        std::max(header->sectionSizeHint(0),
                 ::neverd::limits::gui_config::kChooserViewFunctionNameDigits *
                         textDigit +
                     iconRoom);
    for (const auto format : FunctionColumnsKept)
      for (int i = 1; i <= last; ++i)
        if (model_->column(i).format == format)
          keptColumns_.append(i);
  } else if (model_->column(last).format == ChooserModel::Format::Literal) {
    // Keep the address, then the other context in reading order. For
    // computed text its evidence comes immediately after the address.
    primaryLeast_ = startWidth(last);
    for (int i = 0; i < last; ++i) {
      if (model_->column(i).field == QLatin1String("status"))
        keptColumns_.insert(1, i);
      else
        keptColumns_.append(i);
    }
  }
  if (!keptColumns_.isEmpty()) {
    header->setStretchLastSection(false);
    columnWidths_.resize(model_->columnCount());
    if (kind == ChooserKind::Functions) {
      // Stretch disables the grip between Name and Segment. Leave it
      // interactive and remember a chosen width (zero means automatic).
      header->setSectionResizeMode(primary, QHeaderView::Interactive);
      connect(header, &QHeaderView::sectionResized, this,
              [this](int column, int, int width) {
                // A hidden sidebar can fit its headings while loading.
                // That is not a choice of width for the first reveal.
                if (column == 0 && table_->isVisible())
                  columnWidths_[0] = width;
              });
    } else {
      header->setSectionResizeMode(primary, QHeaderView::Stretch);
    }
    connect(header, &QHeaderView::sortIndicatorChanged, this,
            [this] { fitColumns(); });
  }
  for (int i = 0; i <= last; ++i) {
    if (i == primary)
      continue;
    const int width = i == last && kind == ChooserKind::CrossReferences
                          ? header->sectionSizeHint(i)
                          : startWidth(i);
    header->resizeSection(i, width);
    if (!keptColumns_.isEmpty())
      columnWidths_[i] = width;
  }
  keepTranslated(*this, [this] {
    filter_->setPlaceholderText(tr("Quick filter"));
    filter_->setAccessibleName(filter_->placeholderText());
    if (filterToggle_) {
      filterToggle_->setAccessibleName(filter_->placeholderText());
      filterToggle_->setToolTip(
          filter_->placeholderText() + QStringLiteral(" (") +
          QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText) +
          QLatin1Char(')'));
    }
    updateStatus();
  });
}

void ChooserView::advanceComputedStrings() {
  if (!scanning_ || scanInFlight_)
    return;
  if (!session_.loaded()) {
    scanning_ = false;
    scanButton_->setText(tr("Scan all functions"));
    scanStatus_->setText(tr("Open a binary first"));
    return;
  }
  scanInFlight_ = true;
  const auto serial = scanSerial_;
  scanStatus_->setText(tr("Analyzing function %1…")
                           .arg(computedScan_.value("done").toInteger() + 1));
  // Both the catalogue and its pages stay in the first existing analysis
  // replica. The owner's navigation and project writes keep their worker.
  session_.analysisQueries({}, this).subscribe(
      {QStringLiteral("computed_strings_step"), {}}, this,
      [this, serial](const QJsonObject &response) {
        if (serial != scanSerial_)
          return;
        scanInFlight_ = false;
        if (response.value("status") != QLatin1String("ok")) {
          scanning_ = false;
          scanButton_->setText(tr("Scan all functions"));
          const auto message =
              response.value("error").toObject().value("message").toString(
                  tr("Scan cancelled"));
          scanStatus_->setText(
              workerDiagnostic("computed_strings_step", message));
          return;
        }
        const auto result = response.value("payload").toObject();
        if (result.value("generation") != computedScan_.value("generation") ||
            result.value("rows") != computedScan_.value("rows"))
          model_->setRequest({{"generation", result.value("generation")},
                              {"rows_revision", result.value("rows")}});
        computedScan_ = result;
        const bool complete = result.value("complete").toBool();
        if (complete)
          scanning_ = false;
        scanStatus_->setText(tr("%1 · %2/%3 functions · %4 rows · %5 issues")
                                 .arg(complete    ? tr("Scan finished")
                                      : scanning_ ? tr("Scanning")
                                                  : tr("Paused"))
                                 .arg(result.value("done").toInteger())
                                 .arg(result.value("total").toInteger())
                                 .arg(result.value("rows").toInteger())
                                 .arg(result.value("failures").toInteger()));
        if (!result.value("discovery_error").toString().isEmpty())
          scanStatus_->setText(scanStatus_->text() +
                               tr(" · Discovery failed: ") +
                               result.value("discovery_error").toString());
        // A finished scan leaves nothing to continue: the button names the
        // scan again, faint, until the analysis changes.
        scanButton_->setText(complete    ? tr("Scan all functions")
                             : scanning_ ? tr("Pause")
                                         : tr("Continue"));
        scanButton_->setEnabled(!complete);
        if (scanning_)
          QTimer::singleShot(0, this, &ChooserView::advanceComputedStrings);
      });
}

void ChooserView::showComputedStringDetails() {
  const auto row = model_->rowObject(table_->currentIndex().row());
  if (row.isEmpty())
    return;
  const auto escaped = [&](const char *field) {
    return row.value(QLatin1String(field)).toString().toHtmlEscaped();
  };
  const auto link = [](const QJsonValue &value) {
    const auto text = value.toString().toHtmlEscaped();
    return addressValue(value)
               ? QStringLiteral("<a href=\"%1\">%1</a>").arg(text)
               : text;
  };
  QString html = QStringLiteral("<h3>%1</h3><pre>%2</pre>")
                     .arg(escaped("status"), escaped("text"));
  if (row.value("status") == QLatin1String("conditional")) {
    html +=
        QStringLiteral("<p>%1</p>")
            .arg(tr("Assumes the listed memory and register values at block "
                    "entry, and successful execution through the observation. "
                    "Initializers propose values; reachability is not proved.")
                     .toHtmlEscaped());
    html += QStringLiteral("<p>%1: %2<br>%3: %4<br>%5: %6</p>")
                .arg(tr("Block entry"), link(row.value("block")),
                     tr("Observed after"), link(row.value("instruction")),
                     tr("Data address"), link(row.value("string_address")));
    html += QStringLiteral("<p>%1: %2</p><pre>%3</pre><h4>%4</h4>")
                .arg(tr("Encoding"), escaped("encoding"), escaped("bytes"),
                     tr("Required input bytes"));
    for (const auto &item : row.value("inputs").toArray()) {
      const auto input = item.toObject();
      html += QStringLiteral("%1 = 0x%2 (%3: %4)<br>")
                  .arg(link(input.value("address")),
                       QString::number(input.value("value").toInt(), 16)
                           .rightJustified(2, QLatin1Char('0')),
                       tr("Initializer"), link(input.value("initializer")));
    }
    html += QStringLiteral("<h4>%1</h4>").arg(tr("Required entry registers"));
    for (const auto &item : row.value("entry_registers").toArray()) {
      const auto input = item.toObject();
      html += tr("Register offset %1, %2 bytes = %3<br>")
                  .arg(input.value("offset").toString().toHtmlEscaped())
                  .arg(input.value("bytes").toInt())
                  .arg(input.value("value").toString().toHtmlEscaped());
    }
  }
  auto *dialog = new QDialog(this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setObjectName(QStringLiteral("computedStringDetails"));
  dialog->setWindowTitle(tr("Computed string conditions"));
  dialog->resize(::neverd::limits::gui::kComputedStringDetailsWidth,
                 ::neverd::limits::gui::kComputedStringDetailsHeight);
  auto *layout = new QVBoxLayout(dialog);
  auto *text = new QTextBrowser(dialog);
  text->setOpenLinks(false);
  text->setHtml(html);
  connect(text, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
    if (const auto address = addressValue(url.toString()))
      emit activated(*address);
  });
  layout->addWidget(text);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  layout->addWidget(buttons);
  showModelessDialog(dialog, this, &session_);
}

std::optional<Address> ChooserView::currentAddress() const {
  const auto index = table_->currentIndex();
  return index.isValid() ? model_->addressAt(index.row()) : std::nullopt;
}

std::optional<Address> ChooserView::referenceTarget() const {
  const auto index = table_->currentIndex();
  return index.isValid() ? model_->referenceAddressAt(index.row())
                         : std::nullopt;
}

QString ChooserView::selectedText() const {
  auto rows = table_->selectionModel()->selectedRows();
  if (rows.isEmpty() && table_->currentIndex().isValid())
    rows.append(table_->currentIndex());
  std::sort(rows.begin(), rows.end(),
            [](const QModelIndex &a, const QModelIndex &b) {
              return a.row() < b.row();
            });
  // Columns in the order the header shows them, those that a narrow list has
  // no room for too: what is copied does not depend on how wide the list is.
  const QHeaderView *header = table_->header();
  QStringList lines;
  for (const auto &row : rows) {
    QStringList cells;
    for (int visual = 0; visual < header->count(); ++visual)
      cells.append(
          model_->cachedDisplayText(row.row(), header->logicalIndex(visual)));
    lines.append(cells.join(QLatin1Char('\t')));
  }
  return lines.join(QLatin1Char('\n'));
}

void ChooserView::fitColumns() {
  auto *header = table_->header();
  if (model_->kind() == ChooserKind::CrossReferences) {
    // Reserve the natural address width, not its current stretched width.
    const int stretched = header->sectionSize(header->count() - 1);
    referenceText_.fit(*header, table_->viewport()->width() + stretched -
                                    referenceAddressWidth_);
    return;
  }
  if (keptColumns_.isEmpty())
    return;
  // A list in an order it does not show reads as no order at all, so the
  // column it is sorted by is the first to stay.
  QVector<int> order = keptColumns_;
  if (const int sorted = header->sortIndicatorSection();
      order.contains(sorted)) {
    order.removeOne(sorted);
    order.prepend(sorted);
  }
  // Reserve the primary text first. Keep a prefix of the ordered columns
  // so a less important field never displaces a more important one.
  const int room = table_->viewport()->width();
  int remaining = room;
  QVector<bool> shown(header->count(), false);
  // Remember manual widths even when several columns go at once.
  for (const int column : order)
    if (!header->isSectionHidden(column))
      columnWidths_[column] = header->sectionSize(column);
  for (const int column : order) {
    if (remaining - columnWidths_.at(column) < primaryLeast_)
      break;
    remaining -= columnWidths_.at(column);
    shown[column] = true;
  }
  for (const int column : keptColumns_)
    if (header->isSectionHidden(column) == shown.at(column))
      header->setSectionHidden(column, !shown.at(column));
  if (model_->kind() == ChooserKind::Functions) {
    // resizeSection also emits sectionResized. A narrow dock can borrow
    // the whole row for the name without losing the user's wider layout.
    const QScopedValueRollback<int> keepPreference(columnWidths_[0]);
    const int preferred = columnWidths_.at(0);
    const bool usePreferred =
        remaining < room && preferred > 0 && preferred < room;
    header->resizeSection(0, usePreferred ? preferred : remaining);
  }
  const auto current = table_->currentIndex();
  if (current.isValid() && header->isSectionHidden(current.column()))
    table_->selectionModel()->setCurrentIndex(rowAnchor(*table_, current.row()),
                                              QItemSelectionModel::NoUpdate);
}

void ChooserView::focusFilter() {
  showFilter();
  filter_->setFocus(Qt::ShortcutFocusReason);
  filter_->selectAll();
}

void ChooserView::closeFilter() {
  filter_->clear();
  filterRow_->hide();
  if (filterToggle_)
    filterToggle_->setChecked(false);
  table_->setFocus();
}

void ChooserView::showFilter() {
  filterRow_->show();
  if (filterToggle_)
    filterToggle_->setChecked(true);
}

void ChooserView::setFilterText(const QString &text) {
  showFilter();
  filter_->setText(text);
}

void ChooserView::revealAddress(Address address) {
  locateAddress(address, [this](std::optional<int> row, const QString &error) {
    if (!error.isEmpty())
      return;
    if (!row)
      return;
    const auto index = rowAnchor(*table_, *row);
    table_->setCurrentIndex(index);
    table_->scrollTo(index, QAbstractItemView::PositionAtCenter);
  });
}

void ChooserView::locateAddress(Address address, ChooserModel::Located done) {
  filter_->clear();
  filterTimer_.stop();
  model_->setFilter({});
  model_->locateAddress(address, std::move(done));
}

void ChooserView::resumeLoading() {
  if (!model_->cancelled())
    return;
  error_.clear();
  progressPayload_ = {};
  // Cancel can arrive before the debounce applies the text to the model.
  // Retry the text the user sees, rather than the preceding filter.
  const auto filter = filter_->text().trimmed();
  if (filter != model_->filter())
    model_->setFilter(filter);
  else
    model_->resumeLoading();
  table_->viewport()->update();
  updateStatus();
}

void ChooserView::setDocumentList(QWidget *list) {
  if (documentList_ == list)
    return;
  if (documentList_)
    documentList_->hide();
  documentList_ = list;
  table_->setVisible(!list);
  status_->setVisible(!list);
  filterRow_->setVisible(!list && filterToggle_ && filterToggle_->isChecked());
  if (list) {
    if (layout()->indexOf(list) < 0)
      static_cast<QVBoxLayout *>(layout())->insertWidget(0, list, 1);
    list->show();
    progress_->hide();
    cancel_->hide();
    if (filterToggle_)
      filterToggle_->hide();
    statusTimer_.stop();
  } else {
    updateStatus();
  }
}

void ChooserView::updateStatus() {
  if (documentList_)
    return;
  const bool busy = filterTimer_.isActive() || model_->loading();
  if (busy && !busy_) {
    elapsed_.restart();
    progressPayload_ = {};
    error_.clear();
    statusTimer_.start();
  } else if (!busy) {
    statusTimer_.stop();
    // A viewport can move while an unchanged catalog refresh blocks paging.
    // Its earlier paint could only show placeholders; ask for those visible
    // pages again once the successful refresh releases them.
    if (busy_ && !model_->cancelled() && error_.isEmpty())
      table_->viewport()->update();
  }
  busy_ = busy;
  updateEmptyState(busy);
  progress_->setVisible(busy);
  cancel_->setVisible(busy || model_->cancelled());
  if (filterToggle_)
    filterToggle_->setVisible(!busy && !model_->cancelled() &&
                              error_.isEmpty() &&
                              (model_->total() || !filterRow_->isHidden()));
  cancel_->setText(model_->cancelled() ? tr("Retry") : tr("Cancel"));
  if (busy) {
    const auto total = progressPayload_.value("total").toInteger();
    const auto done = progressPayload_.value("done").toInteger();
    progress_->setFraction(total > 0 ? double(done) / total : -1.0);
    QString text =
        filterTimer_.isActive() ? tr("Waiting to search…")
        : progressPayload_.value("phase").toString().startsWith("sort")
            ? tr("Sorting…")
        : model_->filter().isEmpty() ? tr("Loading…")
                                     : tr("Searching…");
    if (total > 0)
      text += tr(" %1 / %2")
                  .arg(QLocale().toString(done), QLocale().toString(total));
    text += tr(" · %1 s").arg(
        QLocale().toString(elapsed_.elapsed() / 1000.0, 'f', 1));
    status_->setText(text);
    status_->setToolTip(text);
    return;
  }
  if (model_->cancelled()) {
    status_->setText(tr("Search cancelled"));
    status_->setToolTip(tr("Retry or navigate the list to continue loading."));
    return;
  }
  status_->setToolTip(error_);
  if (!error_.isEmpty()) {
    status_->setText(error_);
    return;
  }
  const int total = model_->total();
  const auto current = table_->currentIndex();
  if (current.isValid())
    status_->setText(tr("Line %1 of %2").arg(current.row() + 1).arg(total));
  else
    status_->setText(total == 1 ? tr("1 item") : tr("%n items", "", total));
}

void ChooserView::offerFirstBookmark(QAction *mark) {
  firstBookmark_ = new QToolButton(table_->viewport());
  firstBookmark_->setObjectName(QStringLiteral("bookmarkFirst"));
  firstBookmark_->setDefaultAction(mark);
  firstBookmark_->setAutoRaise(true);
  firstBookmark_->setIconSize(table_->iconSize());
  firstBookmark_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  firstBookmark_->setCursor(Qt::PointingHandCursor);
  firstBookmark_->setFocusPolicy(Qt::StrongFocus);
  const auto refresh = [this, mark] {
    const auto title = commandTitle(mark->text());
    const auto keys = shortcutHint(mark->shortcuts());
    firstBookmark_->setAccessibleName(title);
    firstBookmark_->setText(keys.isEmpty() ? title
                                           : title + QStringLiteral("   ") +
                                                 leftToRight(keys));
    updateEmptyState(busy_);
  };
  connect(mark, &QAction::changed, this, refresh);
  refresh();
}

void ChooserView::updateEmptyState(bool busy) {
  const bool settled = !busy && !model_->cancelled() && error_.isEmpty();
  const bool empty = settled && model_->total() == 0;
  if (empty) {
    empty_->setText(!model_->filter().isEmpty() ? tr("No results")
                    : firstBookmark_            ? tr("No bookmarks yet")
                                                : tr("No items"));
    placeEmptyState();
  } else if (firstBookmark_) {
    firstBookmark_->hide();
  }
  empty_->setVisible(empty);
}

void ChooserView::placeEmptyState() {
  // A little above the middle of the rows' area, where the eye rests.
  const QRect area = table_->viewport()->rect();
  const int margin = ::neverd::limits::gui_config::kChooserViewEmptyMargin;
  const int width = std::max(0, area.width() - 2 * margin);
  if (!model_->filter().isEmpty()) {
    // Give the search mark only spare space. A short split still gets the
    // message, and the footer reports the count instead of repeating it.
    if (firstBookmark_)
      firstBookmark_->hide();
    empty_->setGeometry(margin, 0, width, area.height());
    return;
  }
  const int height = empty_->heightForWidth(width);
  // The action belongs to the empty viewport, never to the model. Keep
  // the message alone when the pane is too small.
  int blockHeight = height;
  if (firstBookmark_) {
    const QSize button = firstBookmark_->sizeHint();
    const int gap = ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing;
    const bool fits = button.width() <= width &&
                      height + gap + button.height() <= area.height();
    if (fits) {
      blockHeight += gap + button.height();
      firstBookmark_->setGeometry((area.width() - button.width()) / 2,
                                  (area.height() - blockHeight) * 2 / 5 +
                                      height + gap,
                                  button.width(), button.height());
    }
    firstBookmark_->setVisible(fits);
  }
  empty_->setGeometry(margin,
                      std::max(0, (area.height() - blockHeight) * 2 / 5), width,
                      height);
}

void ChooserView::enableCommand(ChooserCommand command, bool enabled) {
  const unsigned bit = 1u << unsigned(command);
  commands_ = enabled ? commands_ | bit : commands_ & ~bit;
}

QKeySequence ChooserView::commandKey(ChooserCommand command) {
#define NEVERD_IDA_CHOOSER_COMMAND(IdaAction, Shortcut, QtShortcut, Command)   \
  if (command == ChooserCommand::Command)                                      \
    return QKeySequence(QStringLiteral(QtShortcut), QKeySequence::PortableText);
#include "IdaActions.def"
  return {};
}

std::optional<ChooserCommand>
ChooserView::commandFor(const QKeySequence &key) const {
#define NEVERD_IDA_CHOOSER_COMMAND(IdaAction, Shortcut, QtShortcut, Command)   \
  if ((commands_ & (1u << unsigned(ChooserCommand::Command))) &&               \
      key == commandKey(ChooserCommand::Command))                              \
    return ChooserCommand::Command;
#include "IdaActions.def"
  return std::nullopt;
}

bool ChooserView::eventFilter(QObject *object, QEvent *event) {
  // In a narrow Computed strings pane the two commands can leave only a
  // word per line between them. Give the report the whole next line instead.
  if ((event->type() == QEvent::Resize ||
       event->type() == QEvent::LayoutRequest) &&
      scanStatus_ && object == scanStatus_->parent()) {
    auto *bar = scanStatus_->parentWidget();
    auto *grid = static_cast<QGridLayout *>(bar->layout());
    const int room =
        bar->rect().marginsRemoved(grid->contentsMargins()).width() -
        scanButton_->sizeHint().width() - detailsButton_->sizeHint().width() -
        2 * grid->horizontalSpacing();
    const bool beside = room >= scanStatus_->sizeHint().width();
    if (beside != (grid->itemAtPosition(0, 1) != nullptr)) {
      grid->removeWidget(scanStatus_);
      if (beside)
        grid->addWidget(scanStatus_, 0, 1);
      else
        grid->addWidget(scanStatus_, 1, 0, 1, 3);
    }
  }
  if (object == table_->viewport() && event->type() == QEvent::Resize) {
    fitColumns();
    if (model_->kind() == ChooserKind::CrossReferences)
      keepVisibleRow(*table_, *static_cast<QResizeEvent *>(event));
    if (!empty_->isHidden())
      placeEmptyState();
  }
  // Resume before Qt computes a scroll destination. actionTriggered fires
  // before the new slider value is committed; resizing the progress strip
  // from that signal can overwrite the destination on native pixel scrolling.
  if ((object == table_->viewport() || object == table_->verticalScrollBar()) &&
      (event->type() == QEvent::MouseButtonPress ||
       event->type() == QEvent::Wheel))
    resumeLoading();
  if ((object == table_ || object == table_->verticalScrollBar()) &&
      event->type() == QEvent::KeyPress) {
    switch (static_cast<QKeyEvent *>(event)->key()) {
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
    case Qt::Key_Home:
    case Qt::Key_End:
    case Qt::Key_Return:
    case Qt::Key_Enter:
      resumeLoading();
      break;
    default:
      break;
    }
  }
  // A list window's own command takes its key before any window-wide one.
  if (object == table_ && (event->type() == QEvent::ShortcutOverride ||
                           event->type() == QEvent::KeyPress)) {
    const auto *pressed = static_cast<QKeyEvent *>(event);
    if (const auto command =
            commandFor(QKeySequence(pressed->keyCombination()))) {
      event->accept();
      if (event->type() == QEvent::KeyPress)
        if (const auto address = currentAddress())
          emit commandRequested(*command, *address);
      return true;
    }
  }
  if (event->type() != QEvent::KeyPress)
    return QWidget::eventFilter(object, event);
  auto *key = static_cast<QKeyEvent *>(event);
  if (pinnedFilter_ && object == filter_) {
    // The dialog handles navigation and acceptance. The first Escape
    // clears a query in place; with an empty field it closes the dialog.
    if (key->key() == Qt::Key_Escape && !filter_->text().isEmpty()) {
      filter_->clear();
      return true;
    }
    return false;
  }
  if (object == filter_ && key->key() == Qt::Key_Escape) {
    closeFilter();
    return true;
  }
  if (object == filter_ &&
      (key->key() == Qt::Key_Down || key->key() == Qt::Key_Return)) {
    table_->setFocus();
    if (!table_->currentIndex().isValid() && model_->total())
      table_->setCurrentIndex(rowAnchor(*table_, 0));
    return key->key() == Qt::Key_Down;
  }
  if (object == table_) {
    if (model_->filterable() && key->matches(QKeySequence::Find)) {
      focusFilter();
      return true;
    }
    if (key->matches(QKeySequence::Copy)) {
      QApplication::clipboard()->setText(selectedText());
      return true;
    }
    // Typing starts a quick filter, as in the classic list windows.
    const QString text = key->text();
    if (model_->filterable() && !text.isEmpty() && text.at(0).isPrint() &&
        !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
      focusFilter();
      filter_->setText(filter_->text() + text);
      return true;
    }
  }
  return QWidget::eventFilter(object, event);
}

} // namespace neverd::gui
