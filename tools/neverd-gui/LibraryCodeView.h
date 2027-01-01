#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QVariantList>
#include <QVector>
#include <optional>
#include <utility>

// A reversible projection of one loaded source page. UTF-8 byte offsets are
// validated before conversion to Qt's UTF-16 coordinates. The worker's original
// text remains the only source for copying/exporting or instruction navigation.
// Regions are recognized library operations unless their "kind" names another
// fold, such as the prelude before a definition; only library operations
// count as foldable and follow setFolded.
class LibraryCodeView final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString text READ text NOTIFY changed)
  Q_PROPERTY(QVariantList mappings READ mappings NOTIFY changed)
  Q_PROPERTY(QVariantList regions READ regions NOTIFY changed)
  Q_PROPERTY(int foldableCount READ foldableCount NOTIFY changed)
  Q_PROPERTY(bool anyFolded READ anyFolded NOTIFY changed)
public:
  explicit LibraryCodeView(QObject *parent = nullptr) : QObject(parent) {}
  void reset(const QString &original, const QVariantList &mappings,
             const QJsonArray &regions, qint64 byteOffset = 0,
             bool keepFolded = false, bool sourceBlocks = false,
             const QJsonObject &frameSuffix = {},
             const QJsonObject &frameAlignment = {},
             const QJsonObject &frameViews = {});
  QString text() const { return text_; }
  /// The rows' mappings as the projection shows them: each on the display
  /// line its source line moved to, without the rows a folded block hides.
  /// Read from the projection when first asked for.
  QVariantList mappings() const;
  /// First visible line for a source row, or -1 for an absent/hidden row.
  /// An expanded fill has one source row for all its projected statements.
  int mappedLine(int sourceLine, int *lineCount = nullptr) const;
  /// Holds the projection as it is through several changes to the source
  /// or to what is folded, and builds it once as the last hold lets go.  The
  /// projection, its text, lines and mappings, is not to be read meanwhile.
  class Hold {
  public:
    explicit Hold(LibraryCodeView &view) : view_(view) { ++view_.holds_; }
    ~Hold() {
      if (--view_.holds_ == 0 && std::exchange(view_.held_, false))
        view_.rebuild();
    }
    Hold(const Hold &) = delete;
    Hold &operator=(const Hold &) = delete;

  private:
    LibraryCodeView &view_;
  };
  QVariantList regions() const;
  int foldableCount() const;
  /// Some region, library operation or not, shows as its summary.
  bool anyFolded() const { return !folded_.isEmpty(); }
  /// Some library operation shows as its summary.
  bool libraryFolded() const;
  /// Some region of any kind can fold.
  bool canFold() const;
  /// Project an instruction's spelling without editing the source, its
  /// byte positions or the state of any user folds.
  void setAssemblyATT(bool att);
  /// The underlying emitter fragment under a substituted instruction.
  QStringView assemblySource(int position) const;
  bool hasAssembly() const { return !assembly_.isEmpty(); }
  /// Show original layout or reversible locals and shared storage views.
  void setStackLayoutVisible(bool visible);
  bool hasStackLayout() const { return !frame_.edits.isEmpty(); }
  bool compactStack() const { return !stackLayoutVisible_ && hasStackLayout(); }
  bool hidesStackRange(int begin, int end) const;
  bool isStackStorage(QStringView name) const;
  /// Original rows on which a frame member is used, not merely mentioned.
  std::optional<QVector<int>> stackUses(const QString &member) const;
  bool hasProjection() const {
    return compactStack() || hasAssembly() || canFold();
  }
  bool isFolded(const QString &id) const { return folded_.contains(id); }
  /// A region \p id can fold.
  bool hasRegion(const QString &id) const;
  /// The display line showing the start of source line \p sourceLine, -1
  /// past the end.
  int displayLine(int sourceLine) const;
  /// Expand folds intersecting an original source row. Return whether the
  /// display projection changed.
  bool unfoldSourceLine(int sourceLine);
  Q_INVOKABLE void toggleRegion(const QString &id);
  /// Fold or unfold every library operation.
  Q_INVOKABLE void setFolded(bool folded);
  void setRegionFolded(const QString &id, bool folded);
  /// Replace a local section caption without losing regions or fold state.
  void setSectionCaption(const QString &id, const QString &caption);
  /// Visible brace-block headers, separate from recognized library operations.
  struct Block {
    QString id;
    int line;
    bool folded;
  };
  QVector<Block> blocks() const;
  /// The innermost visible or enclosing brace block at a display position.
  QString blockAt(int position) const;
  QSet<QString> foldedBlocks() const;
  /// Long local lists and complete exception details, expanded on demand.
  QSet<QString> defaultDetailBlocks() const;
  void setFoldedBlocks(const QSet<QString> &ids);
  /// Brace topology, unaffected by renamed identifiers or added comments.
  QString blockStructure() const { return blockStructure_; }
  int projectedPosition(int originalPosition) const {
    return displayPosition(originalPosition);
  }
  /// A place kept across a layout change uses an original row and column.
  int originalColumn(int sourceLine, int shownColumn) const;
  int projectedColumn(int sourceLine, int originalColumn) const;
  Q_INVOKABLE QString regionAt(int position) const;
  Q_INVOKABLE int sourceLineAt(int position) const;
  /// At an elided prefix the end of a selection precedes the prefix,
  /// whereas the beginning of the next token follows it.
  int originalPosition(int position, bool end = false) const;
  Q_INVOKABLE QString originalSelection(int begin, int end) const;
  /// Display ranges [begin, end) of folded summaries.
  QVector<QPair<int, int>> foldedRanges() const;
  Q_INVOKABLE void copySelection(int begin, int end) const;
signals:
  void changed();

private:
  struct Span {
    int begin = 0, end = 0;
  };
  struct Region {
    QVariantMap details;
    QString id, summary;
    QVector<Span> spans;
    bool available = false;
    bool library = true;
    int header = -1;
  };
  struct Segment {
    int begin, end, sourceBegin, sourceEnd;
    QString region;
    bool block, replacement, assembly;
  };
  struct StackEdit {
    Span span;
    QString text;
    bool row = false;
  };
  struct Frame {
    QString id, storage;
    bool keepStorage = false;
    QHash<QString, QVector<int>> uses;
    QString array;
    QVector<int> arrayUses;
    QVector<StackEdit> edits;
  };
  Frame frame_;
  bool stackLayoutVisible_ = false;
  bool hiddenFrameBlock(const QString &id) const {
    return compactStack() && !frame_.keepStorage && id == frame_.id;
  }
  void readStackLayout(const QByteArray &bytes, const QJsonObject &frameSuffix,
                       const QJsonObject &frameAlignment,
                       const QJsonObject &frameViews);
  struct Assembly {
    Span span;
    QString intel, att;
  };
  QVector<Assembly> assembly_;
  bool assemblyATT_ = false;
  int displayPosition(int position) const;
  void rebuild();
  std::optional<Region> localDeclarations(int begin, int end, int owner) const;
  void addSourceBlocks(const QByteArray &bytes, const QJsonObject &frameSuffix,
                       const QJsonObject &frameAlignment,
                       const QJsonObject &frameViews);
  QString original_, text_;
  QString blockStructure_;
  QVector<int> sourceLines_, displayLines_;
  QHash<int, int> extraStackLines_;
  QVariantList originalMappings_;
  /// The projected mappings, once someone asked for them.
  mutable QVariantList mappings_;
  mutable bool mappingsBuilt_ = false;
  /// Holds open, and whether a build was asked for under them.
  int holds_ = 0;
  bool held_ = false;
  QVector<Region> regions_;
  QVector<Segment> segments_;
  QSet<QString> folded_;
};
