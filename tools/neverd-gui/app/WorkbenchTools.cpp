//===- WorkbenchTools.cpp - Local reviews in the document area ------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Route local files and review actions to their workbench tabs.
//===----------------------------------------------------------------------===//

#include "BytecodeView.h"
#include "ComparisonDialog.h"
#include "InputFormat.h"
#include "LineageDialog.h"
#include "MainWindow.h"
#include "ObjectInspectorView.h"
#include "ProjectDatabase.h"
#include "QuickStartDialog.h"
#include "web/PackageReviewDialog.h"

#include <QAction>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QMimeData>
#include <QScrollArea>
#include <QSet>
#include <QUrl>

namespace neverd::gui {
namespace {

const QString Inspector = QStringLiteral("object-inspector");
const QString Package = QStringLiteral("package-review");
const QString Compare = QStringLiteral("binary-comparison");
const QString Versions = QStringLiteral("version-graph");

// A narrow split must not impose the full form's minimum size on the
// desktop. These pages adapt their own controls; scroll only as a last
// resort. The package review already provides a scrolling viewport.
QWidget *reviewViewport(QWidget *page) {
  auto *area = new QScrollArea;
  area->setFrameShape(QFrame::NoFrame);
  area->setBackgroundRole(QPalette::Window);
  area->setWidgetResizable(true);
  area->setWidget(page);
  area->setFocusProxy(page);
  area->setAcceptDrops(true);
  return area;
}

bool comparisonReport(const QString &path) {
  return path.endsWith(QLatin1String(".nddiff"), Qt::CaseInsensitive);
}

// A routing hint only. Do not parse archives, contact the worker or read
// the contents of a directory while the pointer travels across the window.
QString suggestedReview(const QFileInfo &info) {
  if (info.isDir())
    return Inspector;
  const auto name = info.fileName().toLower();
  if (name.endsWith(".ndlineage") || comparisonReport(name))
    return Versions;
  const auto ext = info.suffix().toLower();
  if (ext == "ndreview" || web::PackageReviewDialog::recognizes(name))
    return Package;
  if (ext == "o" || ext == "obj" || ext == "lib" || ext == "a")
    return Inspector;
  return {};
}

bool prefersDocument(const QFileInfo &info, const QString &page) {
  if (info.isDir())
    return false;
  if (ProjectDatabase::hasState(info.filePath()))
    return true;
  const auto format = inputFormat(info.filePath());
  // In particular, do not mistake a renamed script or managed assembly
  // for a package. ELF and Mach-O both have relocatable object forms.
  using script::Binary;
  return format.Bytecode != BytecodeKind::None ||
         (format.Image != Binary::Unknown &&
          !(page == Inspector &&
            (format.Image == Binary::Elf || format.Image == Binary::MachO)));
}

} // namespace

bool MainWindow::canInspectOtherFiles() const {
  return !session_.loaded() && !session_.opening() && !hasBytecode();
}

void MainWindow::updateObjectInspector(bool reload) {
  if (!objectInspector_)
    return;
  // A native input can be a database's working copy. A document has
  // bytes to inspect but no native disassembly to navigate.
  const auto native = session_.loaded() ? session_.filePath() : QString();
  objectInspector_->setDisassemblyInput(native);
  const auto target =
      native.isEmpty() && hasBytecode() ? bytecode_->path() : native;
  objectInspector_->followTarget(target, reload);
}

MainWindow::Dock *MainWindow::makeReviewDock(const QString &name) {
  const auto resumeClose = [this] {
    if (isVisible())
      close();
  };
  if (name == Inspector) {
    objectInspector_ =
        new ObjectInspectorView(session_.workerPath(), this, &actions_);
    // A saved project layout can create this dock during Session::opened.
    // The application layout can also create it before any target exists.
    updateObjectInspector();
    connect(objectInspector_, &ObjectInspectorView::disassemblyRequested, this,
            [this](Address address) { navigate(address); });
    connect(objectInspector_, &ObjectInspectorView::compareCopyRequested, this,
            [this](const QString &original, const QString &copy) {
              showReview(Compare);
              comparison_->compareProduced(original, copy);
            });
    connect(objectInspector_, &ObjectInspectorView::workbenchCloseReady, this,
            resumeClose, Qt::QueuedConnection);
    return makeDock(name, QT_TR_NOOP("Object Inspector"),
                    QStringLiteral("view_details"),
                    reviewViewport(objectInspector_));
  }
  if (name == Package) {
    packageReview_ = new web::PackageReviewDialog(session_.workerPath(), this,
                                                  ToolPlacement::Dock);
    return makeDock(name, QT_TR_NOOP("Offline package review"),
                    QStringLiteral("package"), packageReview_);
  }
  if (name == Compare) {
    comparison_ = new ComparisonDialog(
        session_.workerPath(), session_.filePath(), this, ToolPlacement::Dock);
    auto *dock =
        makeDock(name, QT_TR_NOOP("Binary comparison"),
                 QStringLiteral("compare"), reviewViewport(comparison_));
    connect(comparison_, &ComparisonDialog::addToVersionsRequested, this,
            [this](const QString &report) {
              showReview(Versions);
              lineage_->addComparisons({report});
            });
    connect(comparison_, &ComparisonDialog::revealRequested, this,
            [this, dock] { revealReviewDock(dock); });
    return dock;
  }
  if (name == Versions) {
    lineage_ =
        new LineageDialog(session_.workerPath(), this, ToolPlacement::Dock);
    connect(lineage_, &LineageDialog::workbenchCloseReady, this, resumeClose,
            Qt::QueuedConnection);
    return makeDock(name, QT_TR_NOOP("Version comparison graph"),
                    QStringLiteral("lineage"), reviewViewport(lineage_));
  }
  return nullptr;
}

void MainWindow::connectReviewActions() {
  for (const auto &[command, page] :
       {std::pair{ActionId::ViewObjectInspector, Inspector},
        std::pair{ActionId::FilePackageReview, Package},
        std::pair{ActionId::FileCompare, Compare},
        std::pair{ActionId::FileLineage, Versions}})
    connect(actions_.action(command), &QAction::triggered, this,
            [this, page] { showReview(page); });

  connect(actions_.action(ActionId::FileObjectInspector), &QAction::triggered,
          this, [this] {
            const auto path = QFileDialog::getOpenFileName(
                commandWindow(), tr("Inspect an artifact"));
            if (!path.isEmpty())
              showReview(Inspector, {path});
          });
  connect(actions_.action(ActionId::FileObjectInspectorDirectory),
          &QAction::triggered, this, [this] {
            const auto path = QFileDialog::getExistingDirectory(
                commandWindow(), tr("Inspect an artifact folder"));
            if (!path.isEmpty())
              showReview(Inspector, {path});
          });
}

void MainWindow::showReview(const QString &name, const QStringList &paths,
                            QWidget *dropTarget) {
  // A queued drop or an explicit picker can finish after a target opens.
  if (name == Inspector && !paths.isEmpty() && !canInspectOtherFiles())
    return;
  if (auto *start = qobject_cast<QuickStartDialog *>(quickStart_.data()))
    start->enterWorkbench();
  showWorkbench();
  revealReviewDock(dockNamed(name));
  // Revealing a tab is not an open request. Keep the current table and
  // filters, or standalone folder navigation when there is no project.
  if (paths.isEmpty())
    return;
  const auto &path = paths.first();
  if (name == Inspector) {
    objectInspector_->setInput(path);
  } else if (name == Package) {
    if (path.endsWith(".ndreview", Qt::CaseInsensitive) &&
        QFileInfo(path).isFile())
      packageReview_->openJournal(path);
    else
      packageReview_->capturePath(path);
  } else if (name == Compare) {
    if (paths.size() == 2)
      comparison_->setInputs(path, paths.last());
    else if (comparisonReport(path))
      comparison_->openComparison(path);
    else
      comparison_->setInputs({}, path, dropTarget);
  } else if (name == Versions) {
    if (comparisonReport(path))
      lineage_->addComparisons(paths);
    else
      lineage_->openGraph(path);
  }
}

void MainWindow::compareProduced(const QString &path) {
  showReview(Compare);
  comparison_->compareProduced(session_.filePath(), path);
}

bool MainWindow::reviewInWorkbench() const {
  for (const auto &name : {Inspector, Package, Compare, Versions})
    if (auto *dock = docks_.value(name);
        dock && dock->QWidget::window() == this &&
        dock->widget()->isVisible() && !dock->widget()->size().isEmpty())
      return true;
  return false;
}

bool MainWindow::inReview(const QWidget *widget) const {
  const auto within = [widget](const QWidget *page) {
    return page && (page == widget || page->isAncestorOf(widget));
  };
  return within(objectInspector_) || within(comparison_) ||
         within(packageReview_) || within(lineage_);
}

bool MainWindow::canCloseReviews() {
  // A closed or inactive tab may still own edits. Don't destroy any page
  // until all owners, including the native project, agree to quit.
  return (!lineage_ || lineage_->requestWorkbenchClose(this)) &&
         (!objectInspector_ || objectInspector_->requestWorkbenchClose(this)) &&
         (!comparison_ || comparison_->requestWorkbenchClose(this)) &&
         (!packageReview_ || packageReview_->requestWorkbenchClose(this));
}

bool MainWindow::openSavedReview(const QString &path) {
  // Keep File > Open available for loading an object as a program.
  const QFileInfo info(path);
  const auto page = suggestedReview(info);
  if (page.isEmpty() ||
      (!info.isDir() && (page == Inspector || !info.isFile())) ||
      prefersDocument(info, page))
    return false;
  debugPromptPending_.reset();
  loaderPromptPending_.reset();
  closesWithoutFile_ = false;
  showReview(page, {path});
  return true;
}

void MainWindow::handleFileDrop(QWidget *widget, QDropEvent *drop,
                                QuickStartDialog *quickStart) {
  // Accept only an intact local selection, and never signal the source to
  // delete it (including when Shift proposes a move).
  drop->ignore();
  if (!(drop->possibleActions() & (Qt::CopyAction | Qt::LinkAction)))
    return;
  const auto accept = [drop] {
    drop->setDropAction(drop->possibleActions() & Qt::CopyAction
                            ? Qt::CopyAction
                            : Qt::LinkAction);
    drop->accept();
  };
  // Qt delivers moves after an accepted enter. Validate paths again on
  // drop, not on every pointer movement over a large set of reports.
  if (drop->type() == QEvent::DragMove) {
    accept();
    return;
  }
  const auto urls = drop->mimeData()->urls();
  if (urls.isEmpty())
    return;
  QStringList paths;
  QSet<QString> seen;
  qsizetype reports = 0;
  for (const auto &url : urls) {
    if (!url.isLocalFile() || url.hasQuery() || url.hasFragment())
      return;
    const QFileInfo info(url.toLocalFile());
    if (!info.isAbsolute() ||
        (!info.isFile() && !(urls.size() == 1 && info.isDir())))
      return;
    if (urls.size() > 1) {
      const auto key = info.canonicalFilePath();
      if (key.isEmpty() || seen.contains(key))
        return;
      seen.insert(key);
      if (comparisonReport(info.fileName()))
        ++reports;
      else if (const auto hint = suggestedReview(info);
               !hint.isEmpty() && hint != Inspector)
        return;
    }
    paths.append(info.filePath());
  }
  QString page;
  bool automatic = false;
  QWidget *hit = nullptr;
  if (paths.size() > 1) {
    if (reports == paths.size())
      page = Versions;
    else if (paths.size() == 2 && reports == 0)
      page = Compare;
    else
      return;
  } else {
    const auto &path = paths.first();
    const QFileInfo info(path);
    // A widget may be the dock's viewport, not the child under the mouse.
    // Respect an explicit target only inside that page, not its dialogs.
    hit = widget->childAt(drop->position().toPoint());
    if (!hit)
      hit = widget;
    const auto over = [hit](const QWidget *page) {
      return page && page->isVisible() && hit->window() == page->window() &&
             (hit == page || page->isAncestorOf(hit));
    };
    const auto hint = suggestedReview(info);
    const bool inspector = over(objectInspector_);
    if (inspector && (hint.isEmpty() || hint == Inspector))
      page = Inspector;
    else if (over(packageReview_) &&
             (hint.isEmpty() || hint == Package || info.isDir()))
      page = Package;
    else if (over(comparison_) && !info.isDir() &&
             (comparisonReport(path) || hint.isEmpty() || hint == Inspector))
      page = Compare;
    else {
      page = hint;
      automatic = !page.isEmpty();
    }
    if ((inspector || page == Inspector) && !canInspectOtherFiles()) {
      if (inspector || info.isDir())
        return;
      // Outside the inspector a renamed document or an existing project
      // still takes precedence over its object suffix. Probe only on drop.
      if (drop->type() == QEvent::Drop) {
        if (!prefersDocument(info, page))
          return;
        page.clear();
      }
    }
  }
  accept();
  if (drop->type() != QEvent::Drop) {
    if (quickStart) {
      QString hint;
      if (page == Inspector)
        hint = QFileInfo(paths.first()).isDir()
                   ? tr("Drop to inspect this folder")
                   : tr("Drop to inspect this object");
      else if (page == Package)
        hint = tr("Drop to open offline package review");
      else if (page == Compare)
        hint = tr("Drop to compare these files");
      else if (page == Versions)
        hint = tr("Drop to open the version graph");
      quickStart->showDropTarget(true, hint);
    }
    return;
  }

  startupQuickStartPending_ = false;
  // Leave the native drag callback before opening a page or asking about
  // unsaved changes. Inspecting a file must not replace the active program.
  const QPointer<QuickStartDialog> start = quickStart;
  const QPointer<QWidget> target = hit;
  QTimer::singleShot(0, this, [this, start, paths, page, automatic, target] {
    const auto &path = paths.first();
    if (!page.isEmpty() &&
        (!automatic || !prefersDocument(QFileInfo(path), page))) {
      showReview(page, paths, target);
    } else if (start) {
      start->startNew(path);
    } else if (!openElsewhere(path, true)) {
      chooseLoader(path);
    }
  });
}

} // namespace neverd::gui
