#include "LibraryCodeView.h"

#include "ResourceLimits.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace {
QString summaryText(QString text) {
  for (auto &c : text)
    if (!c.isPrint())
      c = QChar(' ');
  return text.simplified().replace("*/", "* /").left(512);
}

// Include parameters on earlier lines when checking the name of a new
// local, but not members of unrelated records in the prelude.
int declarationStart(QStringView source, int brace) {
  while (brace > 0 && source[brace - 1] != ';' && source[brace - 1] != '}')
    --brace;
  return brace;
}

// Use the same declaration boundary for stack projection and for finding
// a leading local list. A qualified use or a similarly named object is not
// a stack declaration.
struct StackDeclaration {
  QRegularExpressionMatch open, close;
};

std::optional<StackDeclaration> stackDeclaration(QStringView first,
                                                 QStringView last) {
  static const QRegularExpression header(QStringLiteral(
      R"(^([ \t]+)((?:_Alignas|alignas)\(([1-9][0-9]*)\) )?struct (?:frame_([0-9A-Fa-f]+) )?\{$)"));
  static const QRegularExpression closing(
      QStringLiteral(R"(^[ \t]+\} (stack_storage|frame[0-9]+);$)"));
  const auto open = header.matchView(first);
  const auto close = closing.matchView(last);
  if (!open.hasMatch() || !close.hasMatch() ||
      open.hasCaptured(4) != (close.capturedView(1) == u"stack_storage"))
    return std::nullopt;
  return StackDeclaration{open, close};
}
} // namespace

void LibraryCodeView::reset(const QString &original,
                            const QVariantList &mappings,
                            const QJsonArray &regions, qint64 byteOffset,
                            bool keepFolded, bool sourceBlocks,
                            const QJsonObject &frameSuffix) {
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
    addSourceBlocks(frameSuffix);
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

void LibraryCodeView::addSourceBlocks(const QJsonObject &frameSuffix) {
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
  // Only an emitted frame can introduce these qualifications. Reuse the
  // brace scanner's treatment of strings and comments for its identifiers.
  const bool mayHaveArray = original_.contains(u") uint8_t stack_storage[") ||
                            original_.contains(u") uint8_t frame");
  const bool mayHaveFrame = mayHaveArray ||
                            original_.contains(u"} stack_storage;") ||
                            original_.contains(u"} frame");
  QVector<Span> names;
  int record = -1;
  Span scope;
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
    if (mayHaveFrame && (c == '_' || c.isLetter()) &&
        (i == 0 ||
         (original_[i - 1] != '_' && !original_[i - 1].isLetterOrNumber()))) {
      int end = i + 1;
      while (end < size &&
             (original_[end] == '_' || original_[end].isLetterOrNumber()))
        ++end;
      names.append({i, end});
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
      if (open.position == scope.begin)
        scope.end = i;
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
        if (mayHaveFrame && !stack.isEmpty() &&
            (QStringView(original_).mid(i).startsWith(u"} stack_storage;") ||
             QStringView(original_).mid(i).startsWith(u"} frame"))) {
          record = open.position;
          auto &owner = stack.back();
          scope = {owner.position, 0};
          // The layout switch owns the record. Only a separate list of
          // locals immediately after that declaration can fold by default.
          const int end = int(original_.indexOf('\n', i));
          const QStringView text(original_);
          if (stack.size() == 1 && firstNewline == open.position + 1 &&
              owner.locals <= open.position && end >= 0 &&
              stackDeclaration(
                  text.mid(owner.locals, firstNewline - owner.locals),
                  text.mid(*closingLine, end - *closingLine)))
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
    if (record >= 0 && block.header == record && block.available &&
        scope.end > block.spans.front().end)
      readStackLayout(block, scope, names, frameSuffix);
    regions_.append(std::move(block));
  }
  if (mayHaveArray && frame_.edits.isEmpty())
    readStackArray(names);
}

void LibraryCodeView::readStackArray(const QVector<Span> &names) {
  // If no typed slot could be recovered, the byte array itself is live.
  // Keep its extent and every index. A byte subscript alone is not proof
  // of a byte access: &a[i] can expose the address to a wider operation.
  static const QRegularExpression array(
      QStringLiteral(
          R"(^[ \t]+((?:_Alignas|alignas)\([0-9]+\) )uint8_t (stack_storage|frame[0-9]+)\[[0-9]+\];$)"),
      QRegularExpression::MultilineOption);
  static const QRegularExpression byteAccess(QStringLiteral(
      R"(^[ \t]*([a-zA-Z_]\w* = |return )?(\w+)\[[0-9]+\](;| = .+;)$)"));
  const auto match = array.match(original_);
  if (!match.hasMatch())
    return;
  const int at = int(match.capturedStart(2));
  const auto owner = std::find_if(
      regions_.cbegin(), regions_.cend(), [at](const Region &block) {
        return block.header >= 0 && block.header < at &&
               block.spans.front().end > at;
      });
  if (owner == regions_.cend())
    return;
  Frame frame;
  frame.storage = match.captured(2);
  frame.keepStorage = true;
  bool bytesOnly = true;
  const int signature = declarationStart(original_, owner->header);
  for (const auto &name : names) {
    if (name.begin < signature)
      continue;
    if (name.begin >= owner->spans.front().end)
      break;
    const auto word =
        QStringView(original_).mid(name.begin, name.end - name.begin);
    if (word == u"frame")
      return;
    if (word == frame.storage) {
      if ((frame.edits.isEmpty() && name.begin != at) ||
          original_[name.begin - 1] == '.' || original_[name.end] == '.' ||
          QStringView(original_).mid(name.begin - 2, 2) == u"->")
        return;
      if (bytesOnly && name.begin != at) {
        const auto next = std::upper_bound(sourceLines_.cbegin(),
                                           sourceLines_.cend(), name.begin);
        const int start = *(next - 1);
        const int end =
            next == sourceLines_.cend() ? original_.size() : *next - 1;
        const auto use = byteAccess.matchView(
            QStringView(original_).mid(start, end - start));
        bytesOnly = use.hasMatch() &&
                    start + use.capturedStart(2) == name.begin &&
                    use.hasCaptured(1) == (use.capturedView(3) == u";");
      }
      frame.edits.push_back({name, QStringLiteral("frame")});
    }
  }
  if (frame.edits.isEmpty())
    return;
  if (bytesOnly)
    frame.edits.prepend(
        {{int(match.capturedStart(1)), int(match.capturedEnd(1))}, {}});
  frame_ = std::move(frame);
}

namespace {
struct StackField {
  quint64 begin, size;
  QString name;
  // Empty for a named byte run, which is not a scalar load/store target.
  QStringView type;
};

struct MemberAccess {
  QString member, text;
  int begin, end;
  QStringView type;
  quint64 delta;
};

// Only a complete fixed-width load or store gives the size of the byte
// access. A pointer argument, for example, does not. Never choose a member
// by proximity or by interpreting its generated name as an offset.
std::optional<MemberAccess> containedAccess(QStringView line, int root,
                                            const QVector<StackField> &fields) {
  static const QRegularExpression access(QStringLiteral(
      R"(^[ \t]*([a-zA-Z_]\w* = |return )?(\*\((u?int(8|16|32|64)_t) \*\)\(\((?:char|u?int8_t) ?\*\)&(\w+) \+ (0|[1-9][0-9]*))\)(;| = .+;)$)"));
  const auto match = access.matchView(line);
  if (!match.hasMatch() || match.capturedStart(5) != root ||
      match.hasCaptured(1) != (match.capturedView(7) == u";"))
    return std::nullopt;
  bool ok;
  const quint64 offset = match.capturedView(6).toUInt(&ok);
  const quint64 width = match.capturedView(4).toUInt() / 8;
  if (!ok || offset % width)
    return std::nullopt;
  const auto next = std::upper_bound(
      fields.cbegin(), fields.cend(), offset,
      [](quint64 at, const StackField &field) { return at < field.begin; });
  if (next == fields.cbegin())
    return std::nullopt;
  const auto &field = *(next - 1);
  const auto delta = offset - field.begin;
  if (field.type.isEmpty() || delta + width > field.size)
    return std::nullopt;
  QString text = field.name;
  if (delta)
    text += QStringLiteral(" + ") + QString::number(delta);
  return MemberAccess{field.name,
                      text,
                      int(match.capturedStart(2)),
                      int(match.capturedEnd(2)),
                      match.capturedView(3),
                      delta};
}
} // namespace

// One array, not separate objects placed next to each other by chance.
// The first integer supplies the element type. A wider member may have
// only narrow accesses of that same type. A corresponding signed/unsigned
// view can name one element, but must not be indexed as a second array.
struct LibraryCodeView::StackViews {
  enum class Access { Scalar, Narrow, AddressOnly };
  struct Element {
    QStringView type;
    quint64 index;
    Access access;
  };
  struct ValueUse {
    QString member;
    Span span;
    int identifier; // -1 for a contained byte-offset access.
    quint64 index;
    int cast = 0;
    bool wrapped = false;
  };
  QHash<QString, Element> elements;
  QVector<StackEdit> edits;
  QVector<ValueUse> values;
  QString suffix;
  QStringView type;
  quint64 first = 0;
  bool address = false;
  bool interior = false;

  void prepare(const QVector<StackField> &fields, quint64 bytes,
               unsigned alignment) {
    if (fields.size() < 2 || fields.front().begin ||
        fields.front().type.isEmpty() || !std::has_single_bit(alignment))
      return;
    const auto &base = fields.front();
    type = base.type;
    if (!fields[1].type.isEmpty()) {
      suffix = fields[1].name;
      first = fields[1].begin / base.size;
    }
    for (const auto &field : fields) {
      const quint64 index = field.begin / base.size;
      if (field.type.isEmpty()) {
        // A byte run may also be an address in its own right. Its
        // length contributes to the extent, never to the alignment.
        if (field.begin % base.size == 0)
          elements.insert(field.name, {u"uint8_t", index, Access::AddressOnly});
        continue;
      }
      // No implicit member or tail padding. All views must start at an
      // element boundary, and the object must retain its alignment.
      if (field.size > alignment || bytes % field.size ||
          field.size < base.size) {
        elements.clear();
        return;
      }
      const bool whole = field.size == base.size;
      elements.insert(field.name, {whole ? field.type : base.type, index,
                                   whole ? Access::Scalar : Access::Narrow});
    }
  }

  void contained(const MemberAccess &use, int start, const StackField &base) {
    if (use.type != base.type || elements.value(use.member).type != base.type) {
      elements.clear();
      return;
    }
    const auto index = elements.value(use.member).index + use.delta / base.size;
    interior |= index > first;
    values.push_back(
        {use.member, {start + use.begin, start + use.end + 1}, -1, index});
  }

  void member(const QString &name, QStringView prefix, QStringView before,
              QStringView after, int at, bool erased) {
    const auto it = elements.constFind(name);
    // No live gap, array decay or subscript on the original byte run.
    // &array[index] and &array are not interchangeable.
    if (it == elements.cend() ||
        (it->access == Access::AddressOnly &&
         (!erased || !QStringView(u",);").contains(after.front())))) {
      elements.clear();
      return;
    }
    int begin = int(prefix.size());
    if (erased) {
      // The local holds the original address. &local would point at
      // the pointer itself.
      address = true;
      if (name != suffix)
        suffix.clear();
      edits.push_back({{begin - 1, at}, {}});
      return;
    }
    if (before.contains('&')) {
      const auto load = QStringLiteral("*(%1 *)&").arg(it->type);
      if (prefix.endsWith(load))
        begin -= int(load.size());
      else if (it->access != Access::Scalar || before.trimmed() != u"&&") {
        elements.clear();
        return;
      }
    } else if (it->access != Access::Scalar) {
      elements.clear();
      return;
    }
    // '*' has lower precedence than a postfix increment. Don't turn
    // division into a comment or a value update into a pointer update.
    const auto rest = after.trimmed();
    if (prefix[begin - 1] == '/' || rest.startsWith(u"++") ||
        rest.startsWith(u"--") || rest.startsWith(u"/*") ||
        rest.startsWith(u"//")) {
      elements.clear();
      return;
    }
    ValueUse use{name, {begin, at + int(name.size())}, at, it->index};
    if (it->index && !suffix.isEmpty()) {
      // Changing a signed view to the array's unsigned type is sound
      // only under an immediate conversion to that same unsigned type.
      // In particular, never index a cast pointer as a second array.
      const auto cast = QStringLiteral("(%1)").arg(type);
      const auto left = prefix.left(begin);
      use.wrapped = left.endsWith(cast + '(') && after.startsWith(')');
      if (use.wrapped || left.endsWith(cast)) {
        use.cast = int(cast.size()) + int(use.wrapped);
        // In return(T)x the cast is also the token separator.
        const int previous = begin - use.cast - 1;
        if (previous >= 0 &&
            (left[previous].isLetterOrNumber() || left[previous] == '_')) {
          use.cast = 0;
          use.wrapped = false;
        }
        if (it->type != type && !type.startsWith('u'))
          suffix.clear();
      } else if (it->type != type) {
        suffix.clear();
      }
      interior |= it->index > first;
    }
    values.push_back(use);
  }

  // Indexing within a single backing array needs no callee information.
  // Moving the suffix into its own object also requires the source IR's
  // proof, tied to the complete layout, never to the spelling of a slot.
  bool project(Frame &frame, const QVector<StackField> &fields, quint64 bytes,
               unsigned alignment, const QJsonObject &proof) {
    if (!interior)
      suffix.clear();
    const auto &base = fields.front();
    const bool split =
        !suffix.isEmpty() && fields[1].begin > base.size &&
        fields[1].begin % alignment == 0 &&
        proof.value("bytes").toInteger(-1) == qint64(bytes) &&
        proof.value("scalar_bytes").toInteger(-1) == qint64(base.size) &&
        proof.value("offset").toInteger(-1) == qint64(fields[1].begin);
    if (!suffix.isEmpty()) {
      frame.array = suffix;
      for (const auto &field : fields)
        if (field.begin)
          frame.arrayUses += frame.uses.value(field.name);
      std::sort(frame.arrayUses.begin(), frame.arrayUses.end());
    }
    for (const auto &use : std::as_const(values)) {
      const auto index = elements.value(use.member).index;
      const bool indexed = index && !suffix.isEmpty();
      if (use.identifier < 0) {
        if (split && !index)
          edits.push_back({use.span, base.name});
        else
          edits.push_back(
              {use.span, QStringLiteral("%1[%2]")
                             .arg(indexed ? suffix : use.member)
                             .arg(use.index - (indexed ? first : index))});
      } else if (indexed) {
        // Keep the replacement bound to the original member token, not
        // the cast or the frame qualifier that disappears before it.
        edits.push_back({{use.span.begin - use.cast, use.identifier}, {}});
        edits.push_back(
            {{use.identifier, use.span.end},
             QStringLiteral("%1[%2]").arg(suffix).arg(index - first)});
        if (use.wrapped)
          edits.push_back({{use.span.end, use.span.end + 1}, {}});
      } else {
        edits.push_back({{use.span.begin, use.identifier},
                         split ? QString{} : QStringLiteral("*")});
      }
    }
    frame.edits = std::move(edits);
    return split;
  }

  bool complete(const Frame &frame, const QVector<StackField> &fields) const {
    if (!address || elements.isEmpty())
      return false;
    // Retain unused scalar declarations. A lone address and an unnamed
    // use of its tail do not establish a second view.
    int live = 0;
    for (const auto &field : fields) {
      if (!frame.uses.value(field.name).isEmpty())
        ++live;
      else if (!field.type.isEmpty())
        return false;
    }
    return live > 1;
  }
};

void LibraryCodeView::readStackLayout(const Region &record, Span scope,
                                      const QVector<Span> &names,
                                      const QJsonObject &frameSuffix) {
  // HighC names the record after the function, LLVM C names its instance.
  // Require the whole local declaration, not just a spelling such as "gap0".
  const QStringView source(original_);
  const auto lineOf = [&](int at) {
    return int(std::upper_bound(sourceLines_.cbegin(), sourceLines_.cend(),
                                at) -
               sourceLines_.cbegin()) -
           1;
  };
  const auto line = [&](int row) {
    return source.mid(sourceLines_[row],
                      sourceLines_[row + 1] - sourceLines_[row] - 1);
  };
  const int first = lineOf(record.header);
  const int last = lineOf(record.spans.front().end);
  if (last + 1 >= sourceLines_.size())
    return;
  const auto layout = stackDeclaration(line(first), line(last));
  if (!layout)
    return;
  const auto &[open, close] = *layout;

  Frame frame;
  frame.id = record.id;
  frame.storage = close.captured(1);
  const auto tag = open.hasCaptured(4)
                       ? QStringLiteral("frame_") + open.captured(4)
                       : QString{};
  const int indent = int(open.capturedLength(1));
  const auto alignment = open.capturedView(3).toUInt();
  static const QRegularExpression field(QStringLiteral(
      R"(^([ \t]+)[A-Za-z_][\w *]*[ *]([A-Za-z_]\w*)(?:\[[0-9]+\])*;$)"));
  static const QRegularExpression slot(
      QStringLiteral(R"(^var_m?[0-9A-Fa-f]+_*$)"));
  static const QRegularExpression padding(
      QStringLiteral(R"(^uint8_t gap[0-9A-Fa-f]+_*\[([1-9][0-9]*)\];$)"));
  static const QRegularExpression integerField(QStringLiteral(
      R"(^u?int(8|16|32|64)_t [A-Za-z_]\w*(?:\[([1-9][0-9]*)\])?;$)"));
  // LLVM C omits _Alignas at natural alignment. Look for a generated
  // slot or padding in an anonymous record, not just a name like frame0.
  bool generated = open.hasCaptured(4);
  bool viewMembers = true;
  bool memberAddress = false;
  QVector<QString> members;
  QSet<QString> arrays;
  QSet<int> alignmentGaps;
  QHash<QString, quint64> buffers;
  QVector<StackField> fields;
  std::optional<quint64> offset = 0;
  for (int row = first + 1; row < last; ++row) {
    const auto declaration = field.matchView(line(row));
    if (!declaration.hasMatch() || declaration.capturedLength(1) <= indent)
      return;
    const QString member = declaration.captured(2);
    const auto text = line(row).trimmed();
    const auto gap = padding.matchView(text);
    const bool atPlace = slot.match(member).hasMatch() || gap.hasMatch();
    generated |= atPlace;
    viewMembers &= atPlace;
    if (frame.uses.contains(member))
      return;
    // An integer followed immediately by a byte gap may represent the
    // beginning of a larger address-only buffer. The two declarations
    // have no implicit padding between them, even after an opaque type.
    if (gap.hasMatch() && !members.isEmpty() && open.hasCaptured(2)) {
      const auto previous = integerField.matchView(line(row - 1).trimmed());
      const auto bytes = gap.capturedView(1).toUInt();
      if (previous.hasMatch() && !previous.hasCaptured(2) && bytes &&
          slot.match(members.back()).hasMatch()) {
        const quint64 width = previous.capturedView(1).toUInt() / 8;
        if (bytes % width == 0)
          buffers.insert(members.back(), width + bytes);
      }
    }
    frame.uses.insert(member, {});
    members.append(member);
    if (text.contains('['))
      arrays.insert(member);
    // One subscript on a multidimensional field can still yield an array.
    memberAddress |= text.contains(u"][");
    // Only count an exact prefix with no possible implicit alignment
    // bytes. A pointer, aggregate or unknown declaration ends that proof.
    if (!offset)
      continue;
    const auto integer = integerField.matchView(text);
    const auto bytes =
        integer.hasMatch() ? integer.capturedView(1).toUInt() / 8 : 0;
    if (!bytes || *offset % bytes) {
      offset.reset();
      continue;
    }
    // An address may reach a named tail with no direct uses. Count the
    // entire array. Only byte runs have the address-only view contract.
    if (integer.hasCaptured(2)) {
      const quint64 count = integer.capturedView(2).toUInt();
      if (!count || !atPlace) {
        offset.reset();
        continue;
      }
      if (!text.startsWith(u"uint8_t "))
        viewMembers = false;
      else if (!gap.hasMatch())
        fields.push_back({*offset, count, member, {}});
      *offset += count * bytes;
      continue;
    }
    // The object's own alignment can produce exactly this member offset
    // when the entire preceding gap is shorter than one alignment unit.
    // Never infer a boundary from a name, or cross an unknown type.
    if (std::has_single_bit(alignment) && alignment >= bytes &&
        *offset % alignment == 0 && row > first + 1) {
      const auto previous = padding.matchView(line(row - 1).trimmed());
      if (previous.hasMatch() && previous.capturedView(1).toUInt() < alignment)
        alignmentGaps.insert(row - 1);
    }
    fields.push_back({*offset, bytes, member, text.left(text.indexOf(' '))});
    *offset += bytes;
  }
  if (!generated || members.isEmpty())
    return;

  // Aligning the variable needn't round its size up, but aligning a
  // member rounds the entire type up. Keep a gap explicit unless both
  // the next field and the end of the record stay in place.
  if (!offset || !alignment || *offset % alignment)
    alignmentGaps.clear();

  StackViews views;
  if (viewMembers && offset)
    views.prepare(fields, *offset, alignment);

  // A later use of the base can require every earlier use to stay
  // qualified. Collect the names first and decide for the whole record.
  bool frameTaken = false;
  bool unboundedBase = false;
  const int signature = declarationStart(source, scope.begin);
  for (int i = 0; i < names.size() && names[i].begin < scope.end; ++i) {
    const auto [begin, end] = names[i];
    const auto name = source.mid(begin, end - begin);
    // Never introduce pointer initializers that a jump can bypass.
    if (!views.elements.isEmpty() && begin < sourceLines_[first] &&
        (name == u"goto" || name == u"switch"))
      views.elements.clear();
    if (begin < signature ||
        (begin >= sourceLines_[first] && begin < sourceLines_[last + 1]))
      continue;
    if (name != frame.storage) {
      frameTaken |= name == u"frame";
      // A subobject boundary or an unparenthesized member expression
      // can itself be observable even when the value has the same width.
      unboundedBase |= name == u"__builtin_object_size" ||
                       name == u"__builtin_dynamic_object_size" ||
                       name == u"decltype";
      // Do not conflate a member with a local, or remove a live type tag.
      if (frame.uses.contains(name) || name == tag)
        return;
      continue;
    }
    if (begin < sourceLines_[first] || source[begin - 1] == '.' ||
        source.mid(begin - 2, 2) == u"->")
      return;
    const int row = lineOf(begin);
    if (source[end] != '.') {
      const int start = sourceLines_[row];
      if (const auto use = containedAccess(line(row), begin - start, fields)) {
        buffers.remove(use->member);
        frame.edits.push_back({{begin, start + use->end}, use->text});
        frame.uses[use->member].append(row);
        if (!views.elements.isEmpty())
          views.contained(*use, start, fields.front());
      } else {
        unboundedBase = true;
        frame.edits.push_back({{begin, end}, {}});
      }
      continue;
    }
    const auto before = source.mid(names[i - 1].end, begin - names[i - 1].end);
    if (++i >= names.size() || names[i].begin != end + 1)
      return;
    const auto member = source.mid(end + 1, names[i].end - end - 1);
    auto uses = frame.uses.find(member);
    if (uses == frame.uses.end())
      return;
    // The address of a member can expose its neighbours just as surely
    // as &frame. A caller copying 32 bytes from an 8-byte first member
    // needs the following 24 bytes too. An array can decay without '&'.
    memberAddress |= before.contains('&') || (arrays.contains(uses.key()) &&
                                              source[names[i].end] != '[');
    if (buffers.contains(uses.key()) || !views.elements.isEmpty()) {
      const auto prefix = source.left(begin);
      // In (uintptr_t)(&member + n) the addition still uses the
      // original pointer's stride; only the final result is erased.
      const bool erased =
          (prefix.endsWith(u"(uintptr_t)(&") && source[names[i].end] == ')') ||
          prefix.endsWith(u"(uintptr_t)&") || prefix.endsWith(u"(void *)&") ||
          prefix.endsWith(u"(const void *)&");
      if (!erased || !QStringView(u",);").contains(source[names[i].end]))
        buffers.remove(uses.key());
      if (!views.elements.isEmpty())
        views.member(uses.key(), prefix, before, source.mid(names[i].end),
                     end + 1, erased);
    }
    uses->append(row);
    frame.edits.push_back({{begin, end + 1}, {}});
  }
  // Keep an unaccounted base use byte-for-byte. Otherwise a member used
  // solely as a byte address can include its following, unnamed bytes.
  // Do not use a call's length or a slot's name to invent an extent.
  if (unboundedBase)
    buffers.clear();
  for (int n = 1; n < members.size() && !buffers.isEmpty(); ++n)
    if (frame.uses.value(members[n - 1]).isEmpty() ||
        !frame.uses.value(members[n]).isEmpty())
      buffers.remove(members[n - 1]);
  const bool singleBuffer =
      members.size() == 2 && buffers.contains(members.front());
  const bool sharedArray = !unboundedBase && views.complete(frame, fields);
  frame.keepStorage =
      !sharedArray &&
      (unboundedBase || (memberAddress && members.size() > 1 && !singleBuffer));
  const bool split = sharedArray && views.project(frame, fields, *offset,
                                                  alignment, frameSuffix);
  // The old record's alignment is a guarantee, not necessarily a requirement.
  // Only the detached array has a separately proved minimum. Older source
  // pages, shared storage and padding that fixes an offset keep the original.
  QString arrayAlignment = open.captured(2);
  if (split) {
    const qint64 required = frameSuffix.value("alignment").toInteger();
    if (required > 0 && required <= alignment &&
        std::has_single_bit(quint64(required)))
      arrayAlignment = quint64(required) <= fields.front().size
                           ? QString{}
                           : QStringLiteral("%1(%2) ")
                                 .arg(arrayAlignment.section('(', 0, 0))
                                 .arg(required);
  }
  if (frame.keepStorage) {
    // The whole record is needed. Keep the qualifications and preserve
    // the offsets even of accesses before the first escaping address.
    if (frameTaken || frame.uses.contains(QStringLiteral("frame")))
      return;
    const int at = sourceLines_[last] + int(close.capturedStart(1));
    frame.edits.push_back({{at, at + int(frame.storage.size())}, {}});
    for (auto &edit : frame.edits) {
      if (!unboundedBase && !edit.text.isEmpty()) {
        edit.text.prepend(QStringLiteral("frame."));
        continue;
      }
      edit.span.end = edit.span.begin + int(frame.storage.size());
      edit.text = QStringLiteral("frame");
    }
  }
  bool hasMember = frame.keepStorage;
  bool movedAlignment = false;
  for (int row = first + 1; row < last; ++row) {
    const int start = sourceLines_[row];
    const auto declaration = line(row).trimmed();
    const auto &member = members[row - first - 1];
    const int semicolon = sourceLines_[row + 1] - 2;
    const int typeStart = semicolon + 1 - int(declaration.size());
    const bool unused = frame.uses.value(member).isEmpty();
    const bool gap = unused && padding.matchView(declaration).hasMatch();
    if (!frame.keepStorage &&
        (gap || (sharedArray && unused && arrays.contains(member)) ||
         (!frame.array.isEmpty() && member != frame.array &&
          member != fields.front().name))) {
      frame.edits.push_back({{start, sourceLines_[row + 1]}, {}, true});
      continue;
    }
    if (sharedArray) {
      // Leave every surviving declaration's identifier in its own
      // source span. Pointer initializers don't read the array.
      const auto &base = fields.front();
      const auto element = views.elements.value(member);
      const int at = typeStart + int(declaration.indexOf(' ')) + 1;
      QString prefix, suffix;
      if (split && !element.index) {
        frame.edits.push_back({{start + indent, typeStart}, {}});
        hasMember = true;
        continue;
      }
      if (!element.index || split) {
        prefix = arrayAlignment + base.type + ' ';
        suffix =
            QStringLiteral("[%1];").arg(*offset / base.size - element.index);
      } else {
        const auto type = frame.array.isEmpty() ? element.type : base.type;
        prefix = QStringLiteral("%1 *const ").arg(type);
        const QString cast =
            type == base.type ? QString{} : QStringLiteral("(%1 *)").arg(type);
        suffix = QStringLiteral(" = %1&%2[%3];")
                     .arg(cast, base.name)
                     .arg(element.index);
      }
      frame.edits.push_back({{start + indent, at}, prefix});
      frame.edits.push_back({{at + int(member.size()), semicolon + 1}, suffix});
    } else if (const auto extent = buffers.value(member)) {
      // Preserve the scalar's natural alignment inside a shared record,
      // or the original object's explicit alignment for a lone buffer.
      const int at = semicolon - int(member.size());
      const auto type = declaration.left(declaration.indexOf(' '));
      const int from = frame.keepStorage ? typeStart : start + indent;
      const QString prefix =
          frame.keepStorage ? QStringLiteral("%1(%2) ").arg(
                                  open.captured(2).section('(', 0, 0), type)
                            : open.captured(2);
      frame.edits.push_back({{from, at}, prefix + QStringLiteral("uint8_t ")});
      frame.edits.push_back(
          {{semicolon, semicolon + 1}, QStringLiteral("[%1];").arg(extent)});
      ++row;
      frame.edits.push_back(
          {{sourceLines_[row], sourceLines_[row + 1]}, {}, true});
    } else if (frame.keepStorage) {
      // CFrameRecordMembers gives reachable bytes their own name. Move
      // the explicit alignment onto the next integer only for an unused
      // gap with a proven layout. A use of the type itself still precludes
      // the move: its alignment would change.
      if (gap && !unboundedBase && alignmentGaps.contains(row) &&
          !buffers.contains(members[row - first])) {
        movedAlignment = true;
        frame.edits.push_back({{start, sourceLines_[row + 1]}, {}, true});
        const auto next = line(++row);
        const auto spaces = next.left(next.size() - next.trimmed().size());
        const int at = sourceLines_[row];
        frame.edits.push_back({{at, at + int(spaces.size())},
                               spaces.toString() + open.captured(2)});
        continue;
      }
      // These bytes are observable. Keep their real C declaration next
      // to the preceding member rather than taking a row of their own.
      if (gap && row > first + 1)
        frame.edits.push_back(
            {{start - 1, typeStart}, QStringLiteral("  "), true});
      continue;
    } else {
      frame.edits.push_back({{start + indent, typeStart},
                             memberAddress ? open.captured(2) : QString{}});
    }
    hasMember = true;
  }
  if (!hasMember)
    return;
  if (movedAlignment) {
    const int at = sourceLines_[first] + indent;
    frame.edits.push_back({{at, at + int(open.capturedLength(2))}, {}});
  } else if (!frame.keepStorage) {
    frame.edits.push_back(
        {{sourceLines_[first], sourceLines_[first + 1]}, {}, true});
    frame.edits.push_back(
        {{sourceLines_[last], sourceLines_[last + 1]}, {}, true});
  }
  frame_ = std::move(frame);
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

int LibraryCodeView::mappedLine(int sourceLine) const {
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
      const int line = mappedLine(row["line"].toInt());
      if (line < 0)
        continue;
      row["line"] = qsizetype(line);
      mappings_.push_back(row);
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
