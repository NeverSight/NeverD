#include "LibraryCodeView.h"

#include "../common/reading/StackLayout.h"
#include "ResourceLimits.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <string_view>

namespace {
QString summaryText(QString text) {
  for (auto &c : text)
    if (!c.isPrint())
      c = QChar(' ');
  return text.simplified().replace("*/", "* /").left(512);
}

} // namespace

void LibraryCodeView::reset(const QString &original,
                            const QVariantList &mappings,
                            const QJsonArray &regions, qint64 byteOffset,
                            bool keepFolded, bool sourceBlocks,
                            const QJsonObject &frameSuffix,
                            const QJsonObject &frameAlignment,
                            const QJsonObject &frameViews) {
  if (!keepFolded)
    folded_.clear();
  original_ = original;
  originalMappings_ = mappings;
  frame_ = {};
  regions_.clear();
  blockStructure_.clear();
  sourceLines_ = {0};
  for (int i = 0; i < original_.size(); ++i)
    if (original_[i] == '\n')
      sourceLines_.push_back(i + 1);
  assembly_.clear();
  if (sourceBlocks && original_.contains(QLatin1String("__"))) {
    // A worker can decorate source with names and comments. Bind only
    // the exact fragment still present once on its original physical row.
    for (const auto &item : mappings) {
      const auto row = item.toMap();
      const auto spelling = row.value(QStringLiteral("x86_asm")).toMap();
      if (spelling.isEmpty())
        continue;
      const int line = row.value(QStringLiteral("line"), -1).toInt();
      if (line < 0 || line >= sourceLines_.size())
        continue;
      const int first = sourceLines_[line];
      const int end = sourceLines_.value(line + 1, original_.size());
      const auto text = QStringView(original_).mid(first, end - first);
      const auto source = spelling.value(QStringLiteral("source")).toString();
      const auto intel = spelling.value(QStringLiteral("intel")).toString();
      const auto att = spelling.value(QStringLiteral("att")).toString();
      const int at = text.indexOf(source);
      if (source.isEmpty() || at < 0 || at != text.lastIndexOf(source) ||
          source.contains('\n') || intel.isEmpty() || att.isEmpty() ||
          intel.contains('\n') || att.contains('\n'))
        continue;
      // Bind the whole expression above, but project only its terminator
      // for a trailing instruction comment. Identifiers and arguments keep
      // their original positions and remain editable.
      const int prefix = source.endsWith(';') && intel.startsWith(source) &&
                                 att.startsWith(source)
                             ? int(source.size()) - 1
                             : 0;
      assembly_.append({{first + at + prefix, first + at + int(source.size())},
                        intel.mid(prefix),
                        att.mid(prefix)});
    }
  }
  const QByteArray bytes = original.toUtf8();
  auto position = [&](const QJsonValue &value) -> int {
    // Reject absent, fractional, negative and overflowing offsets. No rounding
    // a byte in the middle of a multibyte character onto a Qt position.
    const auto absolute = value.toInteger(-1);
    if (!value.isDouble() || byteOffset < 0 || absolute < byteOffset ||
        absolute - byteOffset > bytes.size())
      return -1;
    const auto local = static_cast<qsizetype>(absolute - byteOffset);
    if (local < bytes.size() &&
        (static_cast<unsigned char>(bytes[local]) & 0xc0) == 0x80)
      return -1;
    return QString::fromUtf8(bytes.constData(), local).size();
  };
  QSet<QString> ids;
  qsizetype spanCount = 0;
  if (regions.size() <=
      ::neverd::limits::gui::kLibraryCodeViewResetRegionsSizeLimit)
    for (const auto &value : regions) {
      const auto object = value.toObject();
      Region region;
      region.details = object.toVariantMap();
      region.id = object["id"].toString();
      region.library = !object.contains("kind");
      region.summary = summaryText(object["display_name"].toString());
      region.available = !region.id.isEmpty() && !region.summary.isEmpty() &&
                         object["foldable"].toBool() &&
                         object["mapping_status"] == "mapped";
      const auto spans = object["spans"].toArray();
      spanCount += spans.size();
      region.available &=
          !spans.isEmpty() &&
          spans.size() <=
              ::neverd::limits::gui::
                  kLibraryCodeViewResetRegionAvailableSpansSizeLimit &&
          spanCount <= ::neverd::limits::gui::
                           kLibraryCodeViewResetRegionAvailableSpanCountLimit;
      if (region.available)
        for (const auto &entry : spans) {
          const auto span = entry.toObject();
          const int begin = position(span["begin_byte"]);
          const int end = position(span["end_byte"]);
          if (begin < 0 || end <= begin) {
            region.available = false;
            break;
          }
          region.spans.push_back({begin, end});
        }
      std::sort(region.spans.begin(), region.spans.end(),
                [](const auto &a, const auto &b) { return a.begin < b.begin; });
      for (qsizetype i = 1; i < region.spans.size(); ++i)
        if (region.spans[i].begin < region.spans[i - 1].end)
          region.available = false;
      if (ids.contains(region.id)) {
        region.available = false;
        for (auto &previous : regions_)
          if (previous.id == region.id)
            previous.available = false;
      }
      ids.insert(region.id);
      regions_.push_back(std::move(region));
    }
  // A partial page and an ambiguous range remain readable in full. Never
  // choose the first overlapping region based on its wire order.
  struct Interval {
    Span span;
    qsizetype region;
  };
  QVector<Interval> intervals;
  for (qsizetype i = 0; i < regions_.size(); ++i)
    if (regions_[i].available)
      for (const auto &span : regions_[i].spans)
        intervals.push_back({span, i});
  std::sort(intervals.begin(), intervals.end(),
            [](auto a, auto b) { return a.span.begin < b.span.begin; });
  int furthest = -1;
  qsizetype owner = 0;
  for (const auto &interval : intervals) {
    if (interval.span.begin < furthest) {
      regions_[owner].available = false;
      regions_[interval.region].available = false;
    }
    if (interval.span.end > furthest) {
      furthest = interval.span.end;
      owner = interval.region;
    }
  }
  // Local brace folds are presentation ranges, not worker semantic evidence.
  // Keep the existing validation and wire budget for library regions intact.
  if (sourceBlocks)
    addSourceBlocks(bytes, frameSuffix, frameAlignment, frameViews);
  QSet<QString> valid;
  for (const auto &region : regions_)
    if (region.available)
      valid.insert(region.id);
  folded_.intersect(valid);
  if (hiddenFrameBlock(frame_.id))
    folded_.remove(frame_.id);
  rebuild();
}

// A C projection can declare hundreds of locals before its first operation.
// Accept only a leading run of the emitter's plain declarators, including
// zeroed availability bits. Never fold a call, arbitrary initializer, label,
// diagnostic, or anything following such a line into this summary.
std::optional<LibraryCodeView::Region>
LibraryCodeView::localDeclarations(int begin, int end, int owner) const {
  static const QRegularExpression declaration(QStringLiteral(
      R"(^    (?:(?:u?int(?:8|16|32|64|128|ptr)_t|bool|float|double|)"
      R"(void\*|struct neverd_aggregate_[0-9a-fA-F]+)\** [a-zA-Z_]\w*|)"
      R"(uint8_t [a-zA-Z_]\w*_known(?:_bytes)?[0-9]* = 0);$)"));
  int count = 0, firstEnd = 0, lastEnd = 0;
  for (int at = begin; at < end;) {
    const int newline = int(original_.indexOf('\n', at));
    if (newline == at && count) {
      ++at;
      continue;
    }
    if (!declaration.matchView(QStringView(original_).mid(at, newline - at))
             .hasMatch())
      break;
    if (++count == 1)
      firstEnd = newline;
    at = lastEnd = newline + 1;
  }
  if (count < ::neverd::limits::gui::kMinFoldedLocalDeclarations)
    return std::nullopt;

  Region block;
  block.id = QStringLiteral("source-locals:%1").arg(owner);
  block.header = begin;
  block.summary = QStringLiteral(" /* … +%1 */\n").arg(count - 1);
  block.spans = {{firstEnd, lastEnd}};
  block.library = false;
  block.available = true;
  block.details = {
      {"id", block.id}, {"kind", "source-block"}, {"default_detail", true}};
  return block;
}

void LibraryCodeView::addSourceBlocks(const QByteArray &bytes,
                                      const QJsonObject &frameSuffix,
                                      const QJsonObject &frameAlignment,
                                      const QJsonObject &frameViews) {
  struct Open {
    int position, ordinal, locals;
  };
  QVector<Open> stack;
  QVector<Region> blocks;
  QString structure;
  int ordinal = 0;
  int metadataOrdinal = 0;
  int remaining = ::neverd::limits::gui::kMaxLibraryViewOrdinal;
  const int size = int(original_.size());
  for (int i = 0; i < size;) {
    const QChar c = original_[i];
    if (QStringView(original_).mid(i, 2) == QLatin1String("//")) {
      const int end = int(original_.indexOf('\n', i + 2));
      i = end < 0 ? size : end;
      continue;
    }
    if (QStringView(original_).mid(i, 2) == QLatin1String("/*")) {
      const int begin = i;
      int depth = 1;
      i += 2;
      while (i < size && depth) {
        const auto pair = QStringView(original_).mid(i, 2);
        if (pair == QLatin1String("/*")) {
          ++depth;
          i += 2;
        } else if (pair == QLatin1String("*/")) {
          --depth;
          i += 2;
        } else {
          ++i;
        }
      }
      if (depth)
        return;
      if (QStringView(original_).mid(begin).startsWith(
              QLatin1String("/* neverd.exception:"))) {
        if (--remaining < 0)
          return;
        ++metadataOrdinal;
        const int newline = int(original_.indexOf('\n', begin));
        const auto closingLine = std::upper_bound(sourceLines_.cbegin(),
                                                  sourceLines_.cend(), i - 1) -
                                 1;
        if (newline >= 0 && newline < *closingLine - 1) {
          Region detail;
          detail.id =
              QStringLiteral("source-exception:%1").arg(metadataOrdinal);
          detail.header = begin;
          detail.summary = QStringLiteral(" …\n");
          detail.spans = {{newline, *closingLine}};
          detail.library = false;
          detail.available = true;
          const QString header = original_.mid(begin, newline - begin);
          const QString body = original_.mid(newline, *closingLine - newline);
          detail.details = {
              {"id", detail.id},
              {"kind", "source-metadata"},
              {"default_detail", header.contains("status=complete,") &&
                                     body.contains("fallback_regions=0\n")}};
          blocks.append(std::move(detail));
        }
      }
      continue;
    }
    // C++ raw strings, including their optional encoding prefix.
    if (c == 'R' && i + 1 < size && original_[i + 1] == '"') {
      const int open = int(original_.indexOf('(', i + 2));
      if (open < 0 || open - i - 2 > 16)
        return;
      const auto delimiter = original_.mid(i + 2, open - i - 2);
      for (const auto ch : delimiter)
        if (ch.isSpace() || ch == '\\' || ch == ')')
          return;
      const QString terminator = ")" + delimiter + "\"";
      const int end = int(original_.indexOf(terminator, open + 1));
      if (end < 0)
        return;
      i = end + int(terminator.size());
      continue;
    }
    // Rust raw strings (r"...", r#"..."# and byte-string prefixes).
    if (c == 'r') {
      int quote = i + 1;
      while (quote < size && original_[quote] == '#')
        ++quote;
      if (quote < size && original_[quote] == '"') {
        const QString terminator = "\"" + QString(quote - i - 1, '#');
        const int end = int(original_.indexOf(terminator, quote + 1));
        if (end < 0)
          return;
        i = end + int(terminator.size());
        continue;
      }
    }
    if (c == '"' || c == '\'' || c == '`') {
      int end = i + 1;
      while (end < size && original_[end] != c) {
        if (c == '\'' && original_[end] == '\n')
          break;
        if (c != '`' && original_[end] == '\\')
          end += 2;
        else
          ++end;
      }
      if (end < size && original_[end] == c) {
        i = end + 1;
        continue;
      }
      // An apostrophe may introduce a Rust lifetime rather than a character.
      if (c != '\'')
        return;
    }
    if (c == '{') {
      if (--remaining < 0)
        return;
      stack.append({i, ++ordinal, i + 2});
      structure += '{';
    } else if (c == '}') {
      if (stack.isEmpty())
        return;
      const auto open = stack.takeLast();
      structure += '}';
      const int firstNewline = int(original_.indexOf('\n', open.position));
      const auto closingLine =
          std::upper_bound(sourceLines_.cbegin(), sourceLines_.cend(), i) - 1;
      // Keep both the header and closing line visible. In particular an
      // `} else {` header must retain its own arrow, tokens and row mapping.
      if (firstNewline >= 0 && firstNewline < *closingLine - 1) {
        Region block;
        block.id = QStringLiteral("source-block:%1").arg(open.ordinal);
        block.header = open.position;
        block.summary = QStringLiteral(" /* … */\n");
        block.spans = {{firstNewline, *closingLine}};
        block.library = false;
        block.available = true;
        block.details = {{"id", block.id}, {"kind", "source-block"}};
        if (stack.size() == 1 && firstNewline == open.position + 1 &&
            (QStringView(original_).mid(i).startsWith(u"} stack_storage;") ||
             QStringView(original_).mid(i).startsWith(u"} frame"))) {
          auto &owner = stack.back();
          // The layout switch owns the record. Only a separate list of
          // locals immediately after that declaration can fold by default.
          const int end = int(original_.indexOf('\n', i));
          const QStringView text(original_);
          if (owner.locals <= open.position && end >= 0 &&
              neverd::reading::isStackDeclaration(
                  text.mid(owner.locals, firstNewline - owner.locals)
                      .toUtf8()
                      .toStdString(),
                  text.mid(*closingLine, end - *closingLine)
                      .toUtf8()
                      .toStdString()))
            owner.locals = end + 1;
        }
        blocks.append(std::move(block));
        if (stack.isEmpty() && firstNewline == open.position + 1 &&
            QStringView(original_).first(firstNewline).endsWith(u") {")) {
          if (auto locals =
                  localDeclarations(open.locals, *closingLine, open.ordinal)) {
            if (--remaining < 0)
              return;
            blocks.append(std::move(*locals));
          }
        }
      }
    }
    ++i;
  }
  if (!stack.isEmpty())
    return;
  blockStructure_ = structure;
  const int semanticRegions = int(regions_.size());
  for (auto &block : blocks) {
    const auto body = block.spans.front();
    for (int index = 0; index < semanticRegions; ++index) {
      const auto &region = regions_[index];
      if (region.id == block.id)
        block.available = false;
      if (region.available)
        for (const auto &span : region.spans) {
          const bool overlaps = body.begin < span.end && span.begin < body.end;
          const bool contained =
              (body.begin <= span.begin && body.end >= span.end) ||
              (span.begin <= body.begin && span.end >= body.end);
          if (overlaps && !contained)
            block.available = false;
        }
    }
    regions_.append(std::move(block));
  }
  readStackLayout(bytes, frameSuffix, frameAlignment, frameViews);
}

void LibraryCodeView::readStackLayout(const QByteArray &bytes,
                                      const QJsonObject &frameSuffix,
                                      const QJsonObject &frameAlignment,
                                      const QJsonObject &frameViews) {
  neverd::reading::StackProof proof{
      frameSuffix.value("bytes").toInteger(),
      frameSuffix.value("scalar_bytes").toInteger(),
      frameSuffix.value("offset").toInteger(),
      frameSuffix.value("alignment").toInteger()};
  if (frameSuffix.isEmpty() && !frameAlignment.isEmpty())
    proof = {frameAlignment.value("bytes").toInteger(),
             0,
             0,
             frameAlignment.value("alignment").toInteger(),
             true,
             frameAlignment.value("element_bytes").toInteger()};
  if (!frameViews.isEmpty()) {
    proof = {};
    proof.Bytes = frameViews.value("bytes").toInteger();
    if (proof.Bytes <= 0 || !frameViews.value("objects").isArray() ||
        !frameViews.value("zeros").isArray())
      return;
    const auto objects = frameViews.value("objects").toArray();
    for (const auto &value : objects) {
      const auto part = value.toObject();
      proof.Objects.push_back({part.value("offset").toInteger(-1),
                               part.value("kind").toString().toStdString()});
    }
    const auto zeros = frameViews.value("zeros").toArray();
    for (const auto &value : zeros) {
      const auto zero = value.toObject();
      proof.Zeros.push_back({zero.value("begin").toInteger(-1),
                             zero.value("end").toInteger(-1),
                             zero.value("offset").toInteger(-1),
                             zero.value("bytes").toInteger()});
      const auto names = zero.value("pointers").toArray();
      if (!names.isEmpty()) {
        auto &fill = proof.Zeros.back();
        fill.Slot = zero.value("slot").toString().toStdString();
        fill.Record = zero.value("record").toString().toStdString();
        for (const auto &name : names)
          fill.Pointers.push_back(name.toString().toStdString());
      }
    }
  }
  const auto plan = neverd::reading::stackLayout(
      std::string_view(bytes.constData(), bytes.size()), proof);
  if (!plan)
    return;

  // UTF-8 here is produced from original_, never external byte offsets.
  // The edits are disjoint and in order. Count each non-ASCII byte only
  // once, including the second UTF-16 unit for a supplementary character.
  size_t cursor = 0;
  int units = 0;
  const auto position = [&](size_t end) {
    if (bytes.size() == original_.size())
      return int(end);
    while (cursor < end) {
      const auto c = static_cast<unsigned char>(bytes[cursor++]);
      units += int((c & 0xc0) != 0x80) + int(c >= 0xf0);
    }
    return units;
  };
  const int header = position(plan->Header);
  const auto owner = std::find_if(
      regions_.cbegin(), regions_.cend(),
      [header](const Region &block) { return block.header == header; });
  if (owner == regions_.cend() || !owner->available)
    return;
  const auto text = [](std::string_view s) {
    return QString::fromUtf8(s.data(), qsizetype(s.size()));
  };
  if (plan->Record)
    frame_.id = owner->id;
  frame_.storage = text(plan->Storage);
  frame_.keepStorage = plan->KeepStorage;
  frame_.array = text(plan->Array);
  for (const auto &[name, rows] : plan->Uses)
    frame_.uses.insert(text(name), QVector<int>(rows.begin(), rows.end()));
  frame_.arrayUses =
      QVector<int>(plan->ArrayUses.begin(), plan->ArrayUses.end());
  cursor = 0;
  units = 0;
  for (const auto &edit : plan->Edits)
    frame_.edits.push_back({{position(edit.Begin), position(edit.End)},
                            text(edit.Text),
                            edit.RemovesRow});
}

void LibraryCodeView::setStackLayoutVisible(bool visible) {
  if (stackLayoutVisible_ == visible)
    return;
  stackLayoutVisible_ = visible;
  if (hasStackLayout()) {
    folded_.remove(frame_.id);
    rebuild();
  }
}

bool LibraryCodeView::isStackStorage(QStringView name) const {
  return hasStackLayout() &&
         (name == frame_.storage ||
          (compactStack() && frame_.keepStorage && name == u"frame"));
}

std::optional<QVector<int>>
LibraryCodeView::stackUses(const QString &member) const {
  if (compactStack() && !frame_.array.isEmpty() && member == frame_.array)
    return frame_.arrayUses;
  const auto it = frame_.uses.constFind(member);
  if (it == frame_.uses.cend())
    return std::nullopt;
  return *it;
}

bool LibraryCodeView::hidesStackRange(int begin, int end) const {
  return compactStack() &&
         std::any_of(frame_.edits.cbegin(), frame_.edits.cend(),
                     [&](const auto &edit) {
                       return begin < edit.span.end && edit.span.begin < end;
                     });
}

QVector<LibraryCodeView::Block> LibraryCodeView::blocks() const {
  QVector<Block> result;
  for (const auto &region : regions_) {
    if (!region.available || region.header < 0 || hiddenFrameBlock(region.id))
      continue;
    const int position = displayPosition(region.header);
    // A parent fold may hide this header. Do not put the child's arrow on
    // the parent's summary, or on a recognized library summary.
    if (originalPosition(position) != region.header)
      continue;
    const int line = int(std::upper_bound(displayLines_.cbegin(),
                                          displayLines_.cend(), position) -
                         displayLines_.cbegin()) -
                     1;
    result.append({region.id, line, isFolded(region.id)});
  }
  return result;
}

QSet<QString> LibraryCodeView::foldedBlocks() const {
  QSet<QString> result;
  for (const auto &region : regions_)
    if (region.header >= 0 && isFolded(region.id))
      result.insert(region.id);
  return result;
}

QSet<QString> LibraryCodeView::defaultDetailBlocks() const {
  QSet<QString> result;
  for (const auto &region : regions_)
    if (region.available && region.details.value("default_detail").toBool())
      result.insert(region.id);
  return result;
}

QString LibraryCodeView::blockAt(int position) const {
  const int source = originalPosition(position);
  const Region *best = nullptr;
  for (const auto &region : regions_)
    if (region.available && region.header >= 0 && source >= region.header &&
        !hiddenFrameBlock(region.id) && source < region.spans.front().end &&
        (!best || region.header > best->header))
      best = &region;
  return best ? best->id : QString();
}

void LibraryCodeView::setFoldedBlocks(const QSet<QString> &ids) {
  for (const auto &region : regions_)
    if (region.header >= 0 && region.available) {
      if (ids.contains(region.id) && !hiddenFrameBlock(region.id))
        folded_.insert(region.id);
      else
        folded_.remove(region.id);
    }
  rebuild();
}

QVariantList LibraryCodeView::regions() const {
  QVariantList result;
  for (const auto &region : regions_) {
    auto details = region.details;
    details["available"] = region.available;
    details["folded"] = folded_.contains(region.id);
    result.push_back(details);
  }
  return result;
}

int LibraryCodeView::foldableCount() const {
  return std::count_if(
      regions_.begin(), regions_.end(),
      [](const auto &region) { return region.available && region.library; });
}

bool LibraryCodeView::libraryFolded() const {
  return std::any_of(regions_.begin(), regions_.end(), [&](const auto &region) {
    return region.library && folded_.contains(region.id);
  });
}

bool LibraryCodeView::canFold() const {
  return std::any_of(regions_.begin(), regions_.end(),
                     [](const auto &region) { return region.available; });
}

bool LibraryCodeView::hasRegion(const QString &id) const {
  return std::any_of(regions_.begin(), regions_.end(), [&](const auto &region) {
    return region.available && region.id == id;
  });
}

int LibraryCodeView::displayLine(int sourceLine) const {
  if (sourceLine < 0 || sourceLine >= sourceLines_.size())
    return -1;
  const int at = displayPosition(sourceLines_[sourceLine]);
  return int(std::upper_bound(displayLines_.cbegin(), displayLines_.cend(),
                              at) -
             displayLines_.cbegin()) -
         1;
}

int LibraryCodeView::originalColumn(int sourceLine, int shownColumn) const {
  if (!compactStack())
    return shownColumn;
  const int start = sourceLines_.at(sourceLine);
  return originalPosition(displayPosition(start) + shownColumn) - start;
}

int LibraryCodeView::projectedColumn(int sourceLine, int originalColumn) const {
  if (!compactStack() || sourceLine < 0 || sourceLine >= sourceLines_.size())
    return originalColumn;
  const int start = sourceLines_[sourceLine];
  return displayPosition(start + originalColumn) - displayPosition(start);
}

void LibraryCodeView::toggleRegion(const QString &id) {
  setRegionFolded(id, !folded_.contains(id));
}

bool LibraryCodeView::unfoldSourceLine(int sourceLine) {
  if (sourceLine < 0 || sourceLine >= sourceLines_.size())
    return false;
  const int begin = sourceLines_[sourceLine];
  // The row's text, without its newline: a block folded under a visible
  // header begins at the header's newline.
  const int end = sourceLine + 1 < sourceLines_.size()
                      ? std::max(begin + 1, sourceLines_[sourceLine + 1] - 1)
                      : int(original_.size());
  bool changed = false;
  if (compactStack() && mappedLine(sourceLine) < 0 &&
      std::any_of(frame_.edits.cbegin(), frame_.edits.cend(),
                  [begin](const auto &edit) {
                    return edit.row && edit.span.begin <= begin &&
                           begin < edit.span.end;
                  })) {
    stackLayoutVisible_ = true;
    changed = true;
  }
  for (const auto &region : regions_)
    if (folded_.contains(region.id))
      for (const auto &span : region.spans)
        if (span.begin < end && span.end > begin) {
          folded_.remove(region.id);
          changed = true;
          break;
        }
  if (changed)
    rebuild();
  return changed;
}

void LibraryCodeView::setSectionCaption(const QString &id,
                                        const QString &caption) {
  for (auto &region : regions_)
    if (region.id == id && !region.library && region.available) {
      if (region.details.value("display_name").toString() == caption)
        return;
      region.details.insert("display_name", caption);
      region.summary = summaryText(caption);
      if (folded_.contains(id))
        rebuild();
      return;
    }
}

void LibraryCodeView::setRegionFolded(const QString &id, bool folded) {
  if (hiddenFrameBlock(id))
    return;
  for (const auto &region : regions_)
    if (region.id == id && region.available) {
      if (folded)
        folded_.insert(id);
      else
        folded_.remove(id);
      rebuild();
      return;
    }
}

void LibraryCodeView::setFolded(bool folded) {
  for (const auto &region : regions_)
    if (region.available && region.library) {
      if (folded)
        folded_.insert(region.id);
      else
        folded_.remove(region.id);
    }
  rebuild();
}

void LibraryCodeView::setAssemblyATT(bool att) {
  if (assemblyATT_ == att)
    return;
  assemblyATT_ = att;
  if (hasAssembly())
    rebuild();
}

QStringView LibraryCodeView::assemblySource(int position) const {
  if (hasAssembly())
    for (const auto &segment : segments_)
      if (segment.assembly && position >= segment.begin &&
          position < segment.end)
        return QStringView(original_).mid(
            segment.sourceBegin, segment.sourceEnd - segment.sourceBegin);
  return {};
}

void LibraryCodeView::rebuild() {
  if (holds_ > 0) {
    held_ = true;
    return;
  }
  struct Fold {
    Span span;
    QString id, summary;
    bool block;
    bool assembly = false;
  };
  QVector<Fold> folds;
  for (const auto &region : regions_)
    if (region.available && folded_.contains(region.id))
      for (const auto &span : region.spans)
        folds.push_back({span, region.id, region.summary, region.header >= 0});
  // Empty ids are display substitutions, not collapsible regions. The
  // enclosing block or library operation still wins when it is folded.
  for (const auto &assembly : std::as_const(assembly_)) {
    const auto &text = assemblyATT_ ? assembly.att : assembly.intel;
    if (QStringView(original_).mid(assembly.span.begin,
                                   assembly.span.end - assembly.span.begin) !=
        text)
      folds.push_back({assembly.span, {}, text, false, true});
  }
  if (compactStack())
    for (const auto &edit : std::as_const(frame_.edits))
      folds.push_back({edit.span, {}, edit.text, edit.row});
  std::sort(folds.begin(), folds.end(), [](const auto &a, const auto &b) {
    if (a.span.begin != b.span.begin)
      return a.span.begin < b.span.begin;
    if (a.span.end != b.span.end)
      return a.span.end > b.span.end;
    return a.block && !b.block;
  });
  text_.clear();
  segments_.clear();
  extraStackLines_.clear();
  int cursor = 0;
  auto append = [&](int begin, int end, const QString &text, const QString &id,
                    bool block = false, bool replacement = false,
                    bool assembly = false) {
    // An erased prefix or row still occupies a source range.
    if (begin == end)
      return;
    const int start = text_.size();
    text_ += text;
    segments_.push_back({start, static_cast<int>(text_.size()), begin, end, id,
                         block, replacement, assembly});
  };
  for (const auto &fold : folds) {
    // Keep a hidden child's folded state, but project only the outermost
    // folded range. Expanding the parent reveals the child as it was.
    if (fold.span.begin < cursor)
      continue;
    // Count only substitutions that actually survive surrounding folds.
    // A repeated mapping is still the original row, not a new instruction.
    if (fold.id.isEmpty() && !fold.assembly) {
      if (const int extra = int(fold.summary.count('\n'))) {
        const int row =
            int(std::upper_bound(sourceLines_.cbegin(), sourceLines_.cend(),
                                 fold.span.begin) -
                sourceLines_.cbegin()) -
            1;
        extraStackLines_[row] += extra;
      }
    }
    append(cursor, fold.span.begin,
           original_.mid(cursor, fold.span.begin - cursor), {});
    append(fold.span.begin, fold.span.end,
           fold.block || fold.id.isEmpty() ? fold.summary
                                           : "/* " + fold.summary + " … */",
           fold.id, fold.block, true, fold.assembly);
    cursor = fold.span.end;
  }
  append(cursor, original_.size(), original_.mid(cursor), {});

  displayLines_ = {0};
  for (int i = 0; i < text_.size(); ++i)
    if (text_[i] == '\n')
      displayLines_.push_back(i + 1);
  mappings_.clear();
  mappingsBuilt_ = false;
  emit changed();
}

int LibraryCodeView::mappedLine(int sourceLine, int *lineCount) const {
  if (sourceLine < 0 || sourceLine >= sourceLines_.size())
    return -1;
  const auto next = std::upper_bound(
      segments_.cbegin(), segments_.cend(), sourceLines_[sourceLine],
      [](int at, const Segment &segment) { return at < segment.sourceBegin; });
  // A hidden statement's address is not evidence for its visible branch
  // header. Explicit navigation expands the original row before selecting
  // it; library-operation summaries retain their existing mapping behavior.
  if (next != segments_.cbegin() && (next - 1)->block)
    return -1;
  if (lineCount)
    *lineCount = 1 + extraStackLines_.value(sourceLine);
  const int at = displayPosition(sourceLines_[sourceLine]);
  return int(std::upper_bound(displayLines_.begin(), displayLines_.end(), at) -
             displayLines_.begin()) -
         1;
}

QVariantList LibraryCodeView::mappings() const {
  if (!mappingsBuilt_) {
    mappings_.clear();
    for (const auto &entry : originalMappings_) {
      auto row = entry.toMap();
      int count = 1;
      const int line = mappedLine(row["line"].toInt(), &count);
      if (line < 0)
        continue;
      for (int i = 0; i < count; ++i) {
        row["line"] = qsizetype(line + i);
        mappings_.push_back(row);
      }
    }
    mappingsBuilt_ = true;
  }
  return mappings_;
}

int LibraryCodeView::displayPosition(int position) const {
  const auto next = std::upper_bound(
      segments_.cbegin(), segments_.cend(), position,
      [](int at, const Segment &segment) { return at < segment.sourceBegin; });
  if (next == segments_.cbegin() || position >= original_.size())
    return int(text_.size());
  const auto &segment = *(next - 1);
  return !segment.replacement ? segment.begin + position - segment.sourceBegin
                              : segment.begin;
}

int LibraryCodeView::originalPosition(int position, bool end) const {
  position = std::clamp(position, 0, static_cast<int>(text_.size()));
  // At a zero-width omission a selection ending here stops before it,
  // while a token starting here belongs to the following visible text.
  if (end && compactStack() && position > 0) {
    const auto next = std::lower_bound(
        segments_.cbegin(), segments_.cend(), position,
        [](const Segment &segment, int at) { return segment.end < at; });
    if (next != segments_.cend() && next->end == position)
      return next->sourceEnd;
  }
  const auto next = std::upper_bound(
      segments_.cbegin(), segments_.cend(), position,
      [](int at, const Segment &segment) { return at < segment.begin; });
  if (next == segments_.cbegin() || position == text_.size())
    return int(original_.size());
  const auto &segment = *(next - 1);
  if (position == segment.begin)
    return segment.sourceBegin;
  return !segment.replacement ? segment.sourceBegin + position - segment.begin
                              : (end ? segment.sourceEnd : segment.sourceBegin);
}

QVector<QPair<int, int>> LibraryCodeView::foldedRanges() const {
  QVector<QPair<int, int>> ranges;
  for (const auto &segment : segments_)
    if (!segment.region.isEmpty())
      ranges.append({segment.begin, segment.end});
  return ranges;
}

QString LibraryCodeView::regionAt(int position) const {
  // A block summary ends its header's row; that newline is not the summary.
  for (const auto &segment : segments_)
    if (position >= segment.begin &&
        position < segment.end - (segment.block ? 1 : 0))
      return segment.region;
  return {};
}

int LibraryCodeView::sourceLineAt(int position) const {
  const int at = originalPosition(position);
  return int(std::upper_bound(sourceLines_.cbegin(), sourceLines_.cend(), at) -
             sourceLines_.cbegin()) -
         1;
}

QString LibraryCodeView::originalSelection(int begin, int end) const {
  if (begin >= end)
    return {};
  const int start = originalPosition(begin);
  return original_.mid(start, originalPosition(end, true) - start);
}

void LibraryCodeView::copySelection(int begin, int end) const {
  if (auto *clipboard = QGuiApplication::clipboard())
    clipboard->setText(originalSelection(begin, end));
}
