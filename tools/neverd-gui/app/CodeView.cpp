#include "CodeView.h"

#include "../Config.h"
#include "../PageBytes.h"
#include "../ResourceLimits.h"
#include "DevicePixels.h"
#include "DiagnosticText.h"
#include "HighlightLocks.h"
#include "Icons.h"
#include "InstructionInspectorDialog.h"
#include "InterpreterRecoveryDialog.h"
#include "KeepTranslated.h"
#include "RenamedPages.h"
#include "Session.h"
#include "SettingsKeys.h"
#include "ShrinkableRow.h"
#include "Theme.h"
#include "WorkerCodes.h"

#include "neverd/sdk/AssemblyView.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QPaintEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QStyleOptionToolButton>
#include <QTextLine>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>
#include <limits>
#include <utility>

namespace neverd::gui {
namespace {

/// The goto label \p line defines and the block address it names: HighC
/// labels a goto's block `L_` and the address in hexadecimal (blockLabel in
/// lib/backend/c/HighC/HighCStmtWriter.cpp), defined as `L_140001010:` or,
/// in Rust, as a loop's `'L_140001010: loop`.
std::optional<std::pair<QStringView, Address>>
labelDefinition(QStringView line) {
  line = line.trimmed();
  if (line.startsWith(u'\''))
    line = line.mid(1);
  if (!line.startsWith(u"L_"))
    return std::nullopt;
  qsizetype end = 2;
  while (end < line.size() && ((line[end] >= u'0' && line[end] <= u'9') ||
                               (line[end] >= u'A' && line[end] <= u'F')))
    ++end;
  if (end == 2 || end >= line.size() || line[end] != u':' ||
      line.mid(end).startsWith(u"::"))
    return std::nullopt;
  bool valid = false;
  const Address address = line.mid(2, end - 2).toULongLong(&valid, 16);
  if (!valid)
    return std::nullopt;
  return std::pair{line.left(end), address};
}
/// The function a frame record's name stands for: HighC declares a
/// function's stack as a record named `frame_` and the function's address in
/// hexadecimal (writeFunctionProjection in
/// lib/backend/c/HighC/HighCFuncWriter.cpp), `frame_140003FE0`.
std::optional<Address> frameRecordAddress(QStringView name) {
  if (!name.startsWith(u"frame_") || name.size() == 6)
    return std::nullopt;
  for (const QChar digit : name.mid(6))
    if (!((digit >= u'0' && digit <= u'9') || (digit >= u'A' && digit <= u'F')))
      return std::nullopt;
  bool valid = false;
  const Address address = name.mid(6).toULongLong(&valid, 16);
  if (!valid)
    return std::nullopt;
  return address;
}

/// Whether \p word stands alone in \p line, rather than in a longer name.
bool containsWord(QStringView line, QStringView word) {
  const auto identifier = [](QChar c) {
    return c.isLetterOrNumber() || c == u'_';
  };
  for (qsizetype at = line.indexOf(word); at >= 0;
       at = line.indexOf(word, at + 1)) {
    const qsizetype end = at + word.size();
    if ((at == 0 || !identifier(line[at - 1])) &&
        (end == line.size() || !identifier(line[end])))
      return true;
  }
  return false;
}

/// How often a drag beyond an edge scrolls the text.
constexpr int DragScrollMs = 40;
/// The fold over the lines before a definition: C's includes and
/// declarations, or the declarations of what LLVM IR refers to.
constexpr char PreludeRegion[] = "prelude";
/// The fold over the attribute groups and metadata after LLVM IR's
/// definition.
constexpr char EpilogueRegion[] = "epilogue";

/// How a representation is colored; Source takes the language the page names.
enum class Dialect {
  C,
  Cpp,
  Rust,
  Go,
  Java,
  JavaScript,
  Markup,
  Python,
  Lua,
  IR,
  LLVM,
  Source
};
struct Representation {
  const char *name;
  const char *title;
  Dialect dialect;
  const char *iconName;
};
constexpr Representation Representations[] = {
#define NEVERD_REPRESENTATION(Name, Title, Kind, Icon)                         \
  {Name, Title, Dialect::Kind, Icon},
#include "Representations.def"
};

const Representation *representationOf(const QString &name) {
  for (const auto &entry : Representations)
    if (name == QLatin1String(entry.name))
      return &entry;
  return nullptr;
}

// Code token roles, colored through the Code* theme colors.
enum CodeRole : int {
  Default,
  Keyword,
  Control,
  Type,
  Number,
  String,
  Comment,
  Function,
  Variable,
  Constant,
  Punctuation,
  Preprocessor,
  FoldSummary,
  AsmMnemonic,
  AsmRegister,
  AsmNumber,
  AsmLabel
};

QColor codeColor(int role) {
  static constexpr ColorRole Map[] = {
      ColorRole::CodeDefault,     ColorRole::CodeKeyword,
      ColorRole::CodeControl,     ColorRole::CodeType,
      ColorRole::CodeNumber,      ColorRole::CodeString,
      ColorRole::CodeComment,     ColorRole::CodeFunction,
      ColorRole::CodeVariable,    ColorRole::CodeConstant,
      ColorRole::CodePunctuation, ColorRole::CodePreprocessor,
      ColorRole::CodeFoldMarker,  ColorRole::ListingMnemonic,
      ColorRole::ListingRegister, ColorRole::ListingNumber,
      ColorRole::ListingCodeName};
  return Theme::instance().color(
      Map[role >= 0 && role < int(std::size(Map)) ? role : 0]);
}

/// The same register ranges and size words as the listing. They affect
/// color only; the assembly page supplies all branch targets.
int assemblyOperandRole(QStringView word) {
  static const auto roles = [] {
    QHash<QString, int> result;
#define NEVERD_REGISTER_NAME(Family, Name)                                     \
  result.insert(QStringLiteral(Name), AsmRegister);
#define NEVERD_REGISTER_RANGE(Family, Prefix, First, Last, Suffix)             \
  for (int i = First; i <= Last; ++i)                                          \
    result.insert(QStringLiteral(Prefix) + QString::number(i) +                \
                      QStringLiteral(Suffix),                                  \
                  AsmRegister);
#define NEVERD_OPERAND_KEYWORD(Spelling)                                       \
  result.insert(QStringLiteral(Spelling), Type);
#include "ListingVocabulary.def"
    return result;
  }();
  return roles.value(word.toString().toLower(), Default);
}

/// Only a physical instruction or label row reaches here. The quotes and
/// line endings of GNU/Rust, and Go's enclosing comment, are not operands.
void highlightAssembly(StyledLine &line, QStringView label) {
  const QStringView text(line.text);
  auto &spans = line.spans;
  spans.clear();
  auto add = [&](int begin, int end, int role) {
    if (begin < end && role != Default)
      spans.append({begin, end - begin, role, std::nullopt});
  };
  const int comment = int(text.indexOf(u"//"));
  int end = comment < 0 ? int(text.size()) : comment;
  int i = 0;
  while (i < end && text[i].isSpace())
    ++i;
  int close = -1;
  if (i < end && text[i] == u'"') {
    close = int(text.left(end).lastIndexOf(u'"'));
    add(i, i + 1, String);
    ++i;
    end = close;
    if (text.left(end).endsWith(u"\\n\\t"))
      end -= 4;
  }
  bool first = true;
  while (i < end) {
    const auto c = text[i];
    if (!c.isLetterOrNumber() && c != u'.' && c != u'_') {
      ++i;
      continue;
    }
    const int begin = i++;
    while (i < end &&
           (text[i].isLetterOrNumber() || text[i] == u'.' || text[i] == u'_'))
      ++i;
    const auto word = text.mid(begin, i - begin);
    const int role = word == label ? AsmLabel
                     : first       ? AsmMnemonic
                     : c.isDigit() ? AsmNumber
                                   : assemblyOperandRole(word);
    add(begin, i, role);
    first = false;
  }
  if (close >= 0)
    add(end, close + 1, String);
  if (comment >= 0)
    add(comment, int(text.size()), Comment);
}

/// What resting on a function's name shows, from the worker's function_type:
/// its type, which Hex-Rays' hint spells without the name the code already
/// shows, then each parameter after where it is passed.
QString functionHint(const QJsonObject &type) {
  QString declaration = type.value("declaration").toString();
  const QString name = type.value("name").toString();
  if (const auto at = declaration.indexOf(name + QLatin1Char('('));
      !name.isEmpty() && at >= 0)
    declaration =
        declaration.left(at).trimmed() + declaration.mid(at + name.size());
  // A long type breaks after its commas.
  QStringList rows;
  const QStringList pieces = declaration.split(QStringLiteral(", "));
  for (int i = 0; i < pieces.size(); ++i) {
    const QString piece =
        pieces[i] + (i + 1 < pieces.size() ? QStringLiteral(",") : QString());
    if (!rows.isEmpty() && rows.last().size() + 1 + piece.size() <=
                               ::neverd::limits::gui::kCodeViewHintColumns)
      rows.last() += QLatin1Char(' ') + piece;
    else
      rows.append(rows.isEmpty() ? piece : QStringLiteral("    ") + piece);
  }
  const QJsonArray parameters = type.value("parameters").toArray();
  qsizetype width = 0;
  for (const auto &parameter : parameters)
    width = std::max(width,
                     parameter.toObject().value("location").toString().size());
  if (width > 0)
    for (const auto &value : parameters) {
      const QJsonObject parameter = value.toObject();
      const QString kind = parameter.value("type").toString();
      const QString parameterName = parameter.value("name").toString();
      rows.append(parameter.value("location").toString().leftJustified(width) +
                  QStringLiteral("  ") + kind +
                  (parameterName.isEmpty() || kind.endsWith(QLatin1Char('*'))
                       ? QString()
                       : QStringLiteral(" ")) +
                  parameterName);
    }
  return QStringLiteral("<pre style=\"font-family:'%1'; margin:0\">%2</pre>")
      .arg(Theme::instance().codeFont().family(),
           rows.join(QLatin1Char('\n')).toHtmlEscaped());
}

/// A source language's words: control flow, other keywords and types.
struct Vocabulary {
  QSet<QString> control, keywords, types;
};

const Vocabulary &vocabularyOf(Dialect dialect) {
  static const Vocabulary C = {{
#define NEVERD_C_CONTROL(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                               },
                               {
#define NEVERD_C_KEYWORD(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                               },
                               {
#define NEVERD_C_TYPE(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                               }};
  static const Vocabulary Rust = {{
#define NEVERD_RUST_CONTROL(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                  },
                                  {
#define NEVERD_RUST_KEYWORD(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                  },
                                  {
#define NEVERD_RUST_TYPE(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                  }};
  static const Vocabulary Go = {{
#define NEVERD_GO_CONTROL(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                },
                                {
#define NEVERD_GO_KEYWORD(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                },
                                {
#define NEVERD_GO_TYPE(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
                                }};
  static const Vocabulary Cpp = [] {
    Vocabulary Words = C;
    for (const char *Word : {"class",       "namespace",
                             "template",    "typename",
                             "public",      "protected",
                             "private",     "virtual",
                             "override",    "final",
                             "constexpr",   "noexcept",
                             "static_cast", "reinterpret_cast",
                             "const_cast",  "dynamic_cast",
                             "new",         "delete",
                             "this",        "using",
                             "nullptr",     "static_assert",
                             "alignof"})
      Words.keywords.insert(QString::fromLatin1(Word));
    return Words;
  }();
  static const Vocabulary Java = {
      {"if", "else", "switch", "case", "default", "for", "do", "while", "break",
       "continue", "return", "try", "catch", "finally", "throw", "throws",
       "yield"},
      {"abstract", "assert",     "class",    "enum",       "extends",
       "final",    "implements", "import",   "instanceof", "interface",
       "native",   "new",        "package",  "private",    "protected",
       "public",   "record",     "static",   "super",      "synchronized",
       "this",     "transient",  "volatile", "null",       "true",
       "false"},
      {"boolean", "byte", "char", "double", "float", "int", "long", "short",
       "void", "String", "Object", "var"}};
  static const Vocabulary JavaScript = {
      {"await", "break", "case", "catch", "continue", "default", "do", "else",
       "finally", "for", "if", "return", "switch", "throw", "try", "while",
       "yield"},
      {"as",     "async",     "class",      "const", "debugger", "delete",
       "export", "extends",   "false",      "from",  "function", "get",
       "import", "in",        "instanceof", "let",   "new",      "null",
       "of",     "set",       "static",     "super", "this",     "true",
       "typeof", "undefined", "var",        "void",  "with"},
      {"Array", "BigInt", "Boolean", "Map", "Number", "Object", "Promise",
       "Set", "String"}};
  static const Vocabulary Markup = {};
  static const Vocabulary Python = {
      {"if", "elif", "else", "for", "while", "break", "continue", "return",
       "try", "except", "finally", "raise", "yield", "await", "with", "match",
       "case"},
      {"and",  "as",     "assert", "async", "class", "def",    "del",
       "from", "global", "import", "in",    "is",    "lambda", "nonlocal",
       "not",  "or",     "pass",   "False", "True",  "None"},
      {"int", "float", "bool", "str", "bytes", "list", "dict", "tuple", "set"}};
  static const Vocabulary Lua = {
      {"if", "then", "elseif", "else", "for", "while", "repeat", "until", "do",
       "end", "goto", "break", "return"},
      {"and", "or", "not", "in", "local", "function", "nil", "false", "true"},
      {}};
  return dialect == Dialect::JavaScript ? JavaScript
         : dialect == Dialect::Markup   ? Markup
         : dialect == Dialect::Java     ? Java
         : dialect == Dialect::Python   ? Python
         : dialect == Dialect::Lua      ? Lua
         : dialect == Dialect::Cpp      ? Cpp
         : dialect == Dialect::Rust     ? Rust
         : dialect == Dialect::Go       ? Go
                                        : C;
}

/// Whether \p word names one of the integer or floating types the dialect
/// spells by width: Rust's `u64` and `i96`, Go's `uint64`.
bool widthType(Dialect dialect, const QString &word) {
  static const QRegularExpression Rust(QStringLiteral("^[iuf][0-9]+$"));
  static const QRegularExpression Go(QStringLiteral("^(u?int|float)[0-9]+$"));
  return (dialect == Dialect::Rust && Rust.match(word).hasMatch()) ||
         (dialect == Dialect::Go && Go.match(word).hasMatch());
}

/// The dialect a page reads in: its representation's, or for pseudocode in
/// the function's own language the one the page names.
Dialect dialectOf(const QString &representation, const QString &language) {
  const auto *entry = representationOf(representation);
  const Dialect dialect = entry ? entry->dialect
                          : sdk::isAssemblyView(representation.toStdString())
                              ? Dialect::Source
                              : Dialect::C;
  if (dialect != Dialect::Source)
    return dialect;
  if (language == QLatin1String("cpp"))
    return Dialect::Cpp;
  if (language == QLatin1String("rust"))
    return Dialect::Rust;
  if (language == QLatin1String("go"))
    return Dialect::Go;
  if (language == QLatin1String("java"))
    return Dialect::Java;
  if (language == "javascript" || language == "jsx" || language == "tsx")
    return Dialect::JavaScript;
  if (language == "html" || language == "css")
    return Dialect::Markup;
  if (language == QLatin1String("python"))
    return Dialect::Python;
  if (language == QLatin1String("lua"))
    return Dialect::Lua;
  return Dialect::C;
}

/// Source languages share C's comments, strings and preprocessor-like lines.
bool sourceDialect(Dialect dialect) {
  return dialect == Dialect::C || dialect == Dialect::Cpp ||
         dialect == Dialect::Rust || dialect == Dialect::Go ||
         dialect == Dialect::Java || dialect == Dialect::Python ||
         dialect == Dialect::JavaScript || dialect == Dialect::Markup ||
         dialect == Dialect::Lua;
}
const QSet<QString> &llvmWords() {
  static const QSet<QString> words = {
#define NEVERD_LLVM_KEYWORD(Word) QStringLiteral(Word),
#include "CodeVocabulary.def"
  };
  return words;
}

bool identifierStart(QChar c) { return c.isLetter() || c == QLatin1Char('_'); }
bool identifierPart(QChar c) {
  return c.isLetterOrNumber() || c == QLatin1Char('_');
}

/// A token of a line of LLVM IR: a name with its sigil (`@main`, `@"a b"`,
/// `%sub`, `#0`, `!4`, `!llvm.module.flags`), a bare word (`load`, `bb_0`),
/// or a word of the line's comment (`0x3FD8`, `__libc_start_main_ptr`).
struct LLVMToken {
  QString text;
  int begin = 0;
  bool comment = false;
};

/// Whether \p c continues an unquoted LLVM name.
bool llvmNamePart(QChar c) {
  return c.isLetterOrNumber() || c == QLatin1Char('-') ||
         c == QLatin1Char('$') || c == QLatin1Char('.') ||
         c == QLatin1Char('_');
}

/// The tokens of a line of LLVM IR, in order, outside its strings.
QVector<LLVMToken> llvmTokens(QStringView text) {
  QVector<LLVMToken> tokens;
  const int n = int(text.size());
  for (int i = 0; i < n;) {
    const QChar c = text.at(i);
    if (c == QLatin1Char(';')) {
      for (int j = i + 1; j < n;) {
        if (!isTokenCharacter(text.at(j))) {
          ++j;
          continue;
        }
        int end = j;
        while (end < n && isTokenCharacter(text.at(end)))
          ++end;
        tokens.append({text.mid(j, end - j).toString(), j, true});
        j = end;
      }
      break;
    }
    // LLVM escapes a quote in a string, so the next quote ends it.
    if (c == QLatin1Char('"')) {
      const int close = int(text.indexOf(QLatin1Char('"'), i + 1));
      if (close < 0)
        break;
      i = close + 1;
      continue;
    }
    const bool sigil = c == QLatin1Char('@') || c == QLatin1Char('%') ||
                       c == QLatin1Char('#') || c == QLatin1Char('!');
    const int start = i + (sigil ? 1 : 0);
    int end = start;
    if (sigil && end < n && text.at(end) == QLatin1Char('"')) {
      // A quoted global or local name; `!"..."` is a metadata string.
      const int close = int(text.indexOf(QLatin1Char('"'), end + 1));
      if (close < 0)
        break;
      if (c != QLatin1Char('@') && c != QLatin1Char('%')) {
        i = close + 1;
        continue;
      }
      end = close + 1;
    } else {
      while (end < n && llvmNamePart(text.at(end)))
        ++end;
    }
    if (end == start) {
      ++i;
      continue;
    }
    tokens.append({text.mid(i, end - i).toString(), i, false});
    i = end;
  }
  return tokens;
}

/// The token of a line of LLVM IR at \p column, or none.
std::optional<LLVMToken> llvmTokenAt(QStringView text, int column) {
  for (const auto &token : llvmTokens(text))
    if (column >= token.begin && column <= token.begin + int(token.text.size()))
      return token;
  return std::nullopt;
}

/// A global's name without its sigil and quotes, as the binary may name it.
QString llvmGlobalName(const QString &token) {
  QString name = token.mid(1);
  if (name.size() < 2 || !name.startsWith(QLatin1Char('"')) ||
      !name.endsWith(QLatin1Char('"')))
    return name;
  // LLVM escapes what a quoted name cannot hold as two hexadecimal digits.
  const QByteArray quoted = name.mid(1, name.size() - 2).toUtf8();
  QByteArray bytes;
  for (int i = 0; i < quoted.size(); ++i) {
    bool ok = false;
    const int value = quoted[i] == '\\' && i + 2 < quoted.size()
                          ? quoted.mid(i + 1, 2).toInt(&ok, 16)
                          : 0;
    if (ok) {
      bytes.append(char(value));
      i += 2;
    } else {
      bytes.append(quoted[i]);
    }
  }
  return QString::fromUtf8(bytes);
}

/// The lines that define what LLVM IR names: a global or function (`@name`),
/// a type, value or parameter (`%name`), a block (its label `name:`), an
/// attribute group (`#0`) or metadata (`!4`, `!llvm.module.flags`).
QHash<QString, int> llvmDefinitions(QStringView source) {
  QHash<QString, int> found;
  int line = 0;
  for (const QStringView text : source.split(QLatin1Char('\n'))) {
    const auto tokens = llvmTokens(text);
    const auto define = [&](const QString &name) {
      if (!found.contains(name))
        found.insert(name, line);
    };
    if (!tokens.isEmpty() && !tokens.front().comment) {
      const LLVMToken &first = tokens.front();
      const QChar sigil = first.text.front();
      const QStringView after =
          text.mid(first.begin + first.text.size()).trimmed();
      if ((sigil == QLatin1Char('@') || sigil == QLatin1Char('%') ||
           sigil == QLatin1Char('!')) &&
          after.startsWith(QLatin1Char('='))) {
        define(first.text);
      } else if (first.text == QLatin1String("attributes") &&
                 tokens.size() > 1 &&
                 tokens[1].text.startsWith(QLatin1Char('#'))) {
        define(tokens[1].text);
      } else if (first.text == QLatin1String("declare") ||
                 first.text == QLatin1String("define")) {
        // The function, then a definition's parameters.
        bool named = false;
        for (const auto &token : tokens) {
          if (token.comment)
            break;
          if (!named && token.text.startsWith(QLatin1Char('@'))) {
            define(token.text);
            named = true;
          } else if (named && first.text == QLatin1String("define") &&
                     token.text.startsWith(QLatin1Char('%'))) {
            define(token.text);
          }
        }
      } else if (first.begin == 0 && llvmNamePart(sigil) &&
                 after.startsWith(QLatin1Char(':'))) {
        // A block's label, which branches name as `%label`.
        define(QLatin1Char('%') + first.text);
      }
    }
    ++line;
  }
  return found;
}
} // namespace

SourceDefaults &SourceDefaults::instance() {
  static SourceDefaults defaults;
  return defaults;
}

bool SourceDefaults::symbolic() const {
  return QSettings().value(settings::SymbolicSimplification, false).toBool();
}

void SourceDefaults::setSymbolic(bool enabled) {
  if (enabled == symbolic())
    return;
  QSettings().setValue(settings::SymbolicSimplification, enabled);
  emit changed();
}

SourceDefaults::SourceDefaults() : fast_(startsFast()) {}

bool SourceDefaults::startsFast() {
  return QSettings().value(settings::FastPseudocode, false).toBool();
}

void SourceDefaults::setStartsFast(bool enabled) {
  if (enabled == startsFast())
    return;
  QSettings().setValue(settings::FastPseudocode, enabled);
  setFast(enabled);
}

void SourceDefaults::setFast(bool enabled) {
  if (enabled == fast_)
    return;
  fast_ = enabled;
  emit fastChanged();
}

void SourceDefaults::setStackLayout(bool visible) {
  // A search may have revealed a layout in just one pane. An explicit
  // click sets them all, even when it restores the current preference.
  stackLayout_ = visible;
  emit stackLayoutChanged(visible);
}

QString SourceDefaults::assemblySyntax() {
  const auto syntax =
      QSettings().value(settings::InlineAssemblySyntax).toString();
  return syntax == "intel" || syntax == "att" ? syntax : QStringLiteral("auto");
}

bool SourceDefaults::assemblyATT(const QString &format) {
  const auto syntax = assemblySyntax();
  return syntax == "att" ||
         (syntax == "auto" && (format == "ELF" || format == "Mach-O"));
}

void SourceDefaults::setAssemblySyntax(const QString &syntax) {
  if (syntax == assemblySyntax())
    return;
  QSettings().setValue(settings::InlineAssemblySyntax, syntax);
  emit assemblyChanged();
}

QJsonObject SourceDefaults::options(const QString &representation) {
  if (CodeView::isSource(representation) && instance().symbolic())
    return {{"symbolic", true}};
  return {};
}

CodeText::CodeText(Session &session, QWidget *parent)
    : QAbstractScrollArea(parent), session_(session) {
  setFocusPolicy(Qt::StrongFocus);
  setFrameShape(QFrame::NoFrame);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
  viewport()->setCursor(Qt::IBeamCursor);
  viewport()->setMouseTracking(true);
  updateMetrics();
  connect(&Theme::instance(), &Theme::changed, this, [this] {
    ++styleStamp_;
    updateMetrics();
    updateView();
  });
  connect(&session_.highlightLocks(), &HighlightLocks::changed, this,
          &CodeText::updateView);
  // Scrolling moves another name under the mouse.
  for (auto *bar : {verticalScrollBar(), horizontalScrollBar()})
    connect(bar, &QScrollBar::valueChanged, this, [this] {
      ++hintSerial_;
      hintRect_ = {};
    });
  // A new revision changes the shown function's text, and so, once, does an
  // analysis replica that has solved the image's call summaries.
  for (const auto changed :
       {&Session::revisionChanged, &Session::sourceRefined})
    connect(&session_, changed, this, [this] {
      // Read already, ahead of the others that hear of the revision.
      if (std::exchange(readAhead_, false))
        return;
      if (!function_)
        return;
      if (isVisible())
        load(*function_, representation_);
      else
        interrupted_ = true;
    });
  // A view someone looks at reads its page ahead of what else a new revision
  // sets off, and takes the one an edit's reply carried at once: it is there
  // already, and shown before the rest of the workbench does its own work.
  connect(&session_, &Session::shownRevisionChanged, this, [this] {
    // The answer a text that read ahead waited for: it is read as any other,
    // with what was asked of it meanwhile.
    const auto ahead = std::exchange(ahead_, std::nullopt);
    shownAhead_ = ahead.has_value();
    // Only the source that owns a number reads its new spelling. A pending
    // load still needs a request in the new revision.
    if (!ahead && function_ && complete() &&
        !session_.queries().affectsCode(hexAddress(*function_),
                                        representation_)) {
      readAhead_ = true;
      return;
    }
    if (!function_ || !isVisible())
      return;
    readAhead_ = true;
    load(*function_, representation_,
         ahead ? ahead->options : std::optional<QJsonObject>());
  });
  const auto take = [this] {
    if (!readAhead_ || !loading_)
      return;
    // A page gives the next one's place: each is asked for as the one before
    // it is taken.
    rowsUpdated_ = {};
    for (int pages = 0;
         pages < ::neverd::limits::gui::kCodeViewPagesTakenAtOnce && loading_ &&
         session_.deliverNow(this) > 0;
         ++pages) {
    }
    // Shown now, the rows the page changed and no other: the rest read as
    // they did.
    if (loading_)
      return;
    showChanges();
    if (!rowsUpdated_.isEmpty())
      viewport()->repaint(std::exchange(rowsUpdated_, {}));
  };
  // A text that has the change still to show takes its page first.  One that
  // showed it ahead of the answer has nothing new for its reader: it takes
  // the answer behind the views that do (Session::shownRevisionTaken).
  connect(&session_, &Session::shownRevisionAsked, this, [this, take] {
    if (!shownAhead_)
      take();
  });
  connect(&session_, &Session::shownRevisionTaken, this, [this, take] {
    if (shownAhead_)
      take();
  });
  // A rename with the worker writes the name in the places that link the
  // old one, which the pages say: the text reads so at once, and as the
  // worker made it when the answer comes; or as it did where the worker
  // refuses the name.
  connect(&session_, &Session::renaming, this, &CodeText::readAheadOf);
  connect(&session_, &Session::renameRefused, this, &CodeText::takeBack);
  connect(&SourceDefaults::instance(), &SourceDefaults::stackLayoutChanged,
          this, [this](bool visible) {
            if (offersStackLayout() && (complete() || refreshPages_) &&
                library_.hasStackLayout() && stackLayoutVisible() != visible)
              changeProjection(
                  [&] { library_.setStackLayoutVisible(visible); });
          });
  connect(
      &SourceDefaults::instance(), &SourceDefaults::assemblyChanged, this,
      [this] {
        if (!complete() || !library_.hasAssembly())
          return;
        library_.setAssemblyATT(SourceDefaults::assemblyATT(session_.format()));
        rebuildLines();
        cursorColumn_ = std::min(cursorColumn_, int(cursorLineText().size()));
        anchor_.reset();
      });
  // A new default reaches the shown function too, whatever this window
  // chose for it; a hidden window takes it when it shows again.
  connect(&SourceDefaults::instance(), &SourceDefaults::changed, this, [this] {
    if (!function_ || !CodeView::isSource(representation_))
      return;
    auto options = sourceOptions_;
    if (SourceDefaults::instance().symbolic())
      options["symbolic"] = true;
    else
      options.remove("symbolic");
    if (options == sourceOptions_)
      return;
    if (isVisible()) {
      load(*function_, representation_, options);
    } else {
      sourceOptions_ = options;
      interrupted_ = true;
    }
  });
  connect(&session_, &Session::unloaded, this, &CodeText::clear);
  // A drag held beyond an edge scrolls toward it, the faster the farther
  // out, and the selection follows, as in an editor.
  dragScroll_.setInterval(DragScrollMs);
  connect(&dragScroll_, &QTimer::timeout, this, [this] {
    const QRect area = viewport()->rect();
    const auto speed = [](int distance, qreal unit) {
      return std::clamp(1 + int(distance / std::max<qreal>(1, unit)), 1, 20);
    };
    auto *rows = verticalScrollBar();
    if (dragPoint_.y() < 0)
      rows->setValue(rows->value() - speed(-dragPoint_.y(), lineHeight_));
    else if (dragPoint_.y() >= area.height())
      rows->setValue(rows->value() +
                     speed(dragPoint_.y() - area.height(), lineHeight_));
    auto *columns = horizontalScrollBar();
    if (dragPoint_.x() < 0)
      columns->setValue(columns->value() -
                        int(speed(-dragPoint_.x(), charWidth_) * charWidth_));
    else if (dragPoint_.x() >= area.width())
      columns->setValue(
          columns->value() +
          int(speed(dragPoint_.x() - area.width(), charWidth_) * charWidth_));
    dragTo(dragPoint_);
  });
}

void CodeText::updateMetrics() {
  const QFontMetricsF metrics(Theme::instance().codeFont());
  charWidth_ = metrics.horizontalAdvance(QLatin1Char('M'));
  lineHeight_ = int(std::ceil(metrics.lineSpacing()));
  ascent_ = int(std::ceil(metrics.ascent()));
  updateRange();
}

int CodeText::visibleLines() const {
  return std::max(1, viewport()->height() / std::max(1, lineHeight_));
}

void CodeText::updateRange() {
  verticalScrollBar()->setRange(
      0, std::max(0, int(lines_.size()) - visibleLines() + 1));
  verticalScrollBar()->setPageStep(visibleLines());
  // The document extent is independent of its current scroll position.
  const int gutter = textLeft() + horizontalScrollBar()->value();
  horizontalScrollBar()->setRange(0, std::max(0, int(widestLine_ * charWidth_) +
                                                     gutter -
                                                     viewport()->width()));
  horizontalScrollBar()->setPageStep(viewport()->width());
}

void CodeText::resizeEvent(QResizeEvent *event) {
  QAbstractScrollArea::resizeEvent(event);
  updateRange();
  updateMouseCursor(viewport()->mapFromGlobal(QCursor::pos()));
  updateView();
}

void CodeText::scrollContentsBy(int, int) {
  updateMouseCursor(viewport()->mapFromGlobal(QCursor::pos()));
  updateView();
}

void CodeText::cancelOwnerFastRead() {
  if (ownerFastRead_)
    session_.queries().unsubscribe(std::exchange(ownerFastRead_, 0));
}

bool CodeText::showsFastPreview() const {
  return representation_ == CodeView::fastRepresentation() &&
         !lines_.isEmpty() && !pages_.isEmpty() &&
         pages_.front().value("function_only").toBool();
}

void CodeText::cancel(bool finishRunning) {
  ++serial_;
  refreshPages_.reset();
  pendingAddress_.reset();
  // Cancelling hidden-pane work leaves the displayed document and its exact
  // instruction selection intact. A replacement document clears it below.
  if (!complete())
    statusNote_ = {};
  cancelOwnerFastRead();
  session_.cancelAnalysisReads(this, finishRunning);
  if (loading_) {
    sourceOptions_ = renderedOptions_;
    interrupted_ = true;
    loading_ = false;
    if (!showsFastPreview())
      notice_ = [finishRunning] {
        return finishRunning ? tr("Analysis continues in background")
                             : tr("Cancelled");
      };
    emit statusChanged();
  }
}

void CodeText::clearPageData() {
  source_.clear();
  sourceBytes_ = renderedChars_ = renderedRows_ = widestLine_ = 0;
  interrupted_ = false;
  sourceRows_.clear();
  assemblyLinks_.clear();
  assemblyDefinitions_.clear();
  rowLines_.clear();
  pageRows_.clear();
  pageRowsBefore_.clear();
  lineStarts_.clear();
  linesBefore_.clear();
  readyLines_.clear();
  pages_.clear();
  ahead_.reset();
  regions_ = {};
  regionsValid_ = false;
  prelude_ = {};
  epilogue_ = {};
  references_.clear();
  unresolvedDeclaration_.clear();
  declarations_.reset();
  library_.reset({}, {}, {});
  blocksAfterLoad_.clear();
  blockStructureAfterLoad_.clear();
  lines_.clear();
  ++linesStamp_;
  cursorLine_ = cursorColumn_ = 0;
  anchor_.reset();
  selecting_ = false;
  viewport()->setCursor(Qt::IBeamCursor);
  marked_.clear();
  sourceNames_.clear();
  editNames_.clear();
  editMetadata_ = false;
  sourceNameIndex_.clear();
  unread_ = 0;
}

void CodeText::clear() {
  ++DocumentVersion;
  firstDisplayedLine_ = 1;
  complete_ = false;
  cancel();
  selectedAddress_.reset();
  placeAfterLoad_.reset();
  keptPlaces_.clear();
  clearHelperHistory();
  clearPageData();
  function_.reset();
  sourceOptions_ = {};
  renderedOptions_ = {};
  notice_ = {};
  status_.clear();
  updateRange();
  updateView();
  if (!pageLanguage_.isEmpty()) {
    pageLanguage_.clear();
    emit languageChanged();
  }
  emit statusChanged();
}

StyledLine CodeText::sourceListingLine(int row) const {
  // Reuse the first pass over the complete source, including block comments.
  // Keep the listing's palette and token roles distinct from the code pane.
  const auto &line = lines_[row].styled;
  StyledLine result;
  result.text = line.text;
  for (const auto &span : line.spans) {
    ListingRole role;
    switch (span.role) {
    case AsmMnemonic:
      role = ListingRole::Mnemonic;
      break;
    case AsmRegister:
      role = ListingRole::Register;
      break;
    case Comment:
      role = ListingRole::Comment;
      break;
    case String:
      role = ListingRole::String;
      break;
    case AsmLabel:
    case Function:
      role = ListingRole::CodeName;
      break;
    case AsmNumber:
    case Constant:
    case Number:
      role = ListingRole::Number;
      break;
    case Keyword:
    case Control:
    case Type:
      role = ListingRole::Keyword;
      break;
    default:
      continue;
    }
    result.spans.append({span.start, span.length, int(role), std::nullopt});
  }
  return result;
}

void CodeText::showRecovered(const QString &language, const QString &source,
                             int firstLine) {
  clear();
  firstDisplayedLine_ = firstLine;
  representation_ = CodeView::pseudocodeRepresentation();
  pageLanguage_ = language.toLower();
  source_ = source;
  // The view indexes lines and columns, not encoding markers. Export and
  // whole-document copy retain the reader's original text and bytes.
  if (source_.startsWith(QChar::ByteOrderMark))
    source_.remove(0, 1);
  if (source_.contains(u'\r')) {
    source_.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    source_.replace(u'\r', u'\n');
  }
  complete_ = !source.isNull();
  rebuildLines();
  emit languageChanged();
}

void CodeText::setRecoveryStatus(const QString &status) {
  notice_ = {};
  status_ = status;
  emit statusChanged();
}

void CodeText::load(Address function, const QString &representation,
                    std::optional<QJsonObject> options, bool refresh) {
  // A text that reads ahead of a rename's answer is read again when the
  // answer comes, and not before: a page the worker made before it took the
  // rename would bring the name of before it back for a moment.
  if (!refresh && ahead_ && function_ == function &&
      representation_ == representation) {
    ahead_->read = true;
    if (options)
      ahead_->options = std::move(options);
    return;
  }
  ahead_.reset();
  if (refresh)
    session_.analysisQueries({{"address", hexAddress(function)}}, this)
        .listingChanged();
  request(
      0,
      beginLoad(function, representation, std::move(options), false, refresh),
      refresh);
}

quint64 CodeText::beginLoad(Address function, const QString &representation,
                            std::optional<QJsonObject> options, bool here,
                            bool refresh) {
  ++DocumentVersion;
  clearHelperHistory();
  firstDisplayedLine_ = 1;
  const bool same = function_ == function && representation_ == representation;
  const auto nextOptions =
      options.value_or(same ? sourceOptions_
                       : session_.format() == QLatin1String("Plugin")
                           ? QJsonObject()
                           : SourceDefaults::options(representation));
  // Pages that are here are those of the text as a whole, whatever changed.
  const bool displayRefresh =
      !here && !refresh && ((complete_ && !interrupted_) || refreshPages_) &&
      !lines_.isEmpty() && same && nextOptions == sourceOptions_ &&
      session_.queries().sourceDisplayOnly() &&
      CodeView::isSource(representation);
  // Keep the page size for a number: the edit can carry those exact pages.
  pageLines_ = displayRefresh && session_.queries().localNamesOnly()
                   ? ::neverd::limits::gui::kCodeViewNameRefreshPageLines
                   : ::neverd::limits::gui::kCodeViewPageLines;
  complete_ = false;
  // A reload of complete text keeps its place; one a newer reload cuts short
  // keeps the place the first one saved.
  if (!same) {
    placeAfterLoad_.reset();
    selectAllAfterLoad_ = false;
  } else if (!placeAfterLoad_ && !loading_ && !interrupted_ &&
             cursorLine_ < lines_.size())
    placeAfterLoad_ = currentPlace();
  cancel(true);
  selectedAddress_.reset();
  if (displayRefresh)
    refreshPages_.emplace();
  function_ = function;
  representation_ = representation;
  sourceOptions_ = nextOptions;
  if (!same) {
    RecoveryReport = {};
    RecoveryOptions = {};
  }
  if (sourceOptions_.contains("interpreter_recovery")) {
    RecoveryOptions = sourceOptions_.value("interpreter_recovery").toObject();
    RecoveryReport = {};
  }
  unresolvedDeclaration_.clear();
  const quint64 serial = ++serial_;
  if (!same) {
    renderedOptions_ = {};
    lines_.clear();
    readyLines_.clear();
    ++linesStamp_;
    widestLine_ = 0;
    cursorLine_ = cursorColumn_ = 0;
    anchor_.reset();
    verticalScrollBar()->setValue(0);
  }
  inComment_ = false;
  loading_ = true;
  if (!displayRefresh)
    viewport()->setCursor(Qt::IBeamCursor);
  interrupted_ = false;
  // Folding state survives a refresh of the same function as "fold all";
  // a new function opens at its definition, its prelude folded.
  foldAfterLoad_ = same && library_.libraryFolded();
  foldPreludeAfterLoad_ = !same || library_.isFolded(PreludeRegion);
  foldEpilogueAfterLoad_ = !same || library_.isFolded(EpilogueRegion);
  foldDetailsAfterLoad_ = !same;
  blocksAfterLoad_ = same ? library_.foldedBlocks() : QSet<QString>();
  blockStructureAfterLoad_ = same ? library_.blockStructure() : QString();
  if (!same)
    library_.reset({}, {}, {});
  if (here)
    return serial;
  if (!displayRefresh) {
    emit foldingChanged();
    if (!showsFastPreview())
      notice_ = [recovering = sourceOptions_.contains("interpreter_recovery")] {
        return recovering ? tr("Recovering interpreter control flow…")
                          : tr("Decompiling…");
      };
  }
  emit statusChanged();
  return serial;
}

QRegion CodeText::takePages(const QVector<QJsonObject> &pages) {
  // As a read of the function it shows again, whose pages are here already.
  beginLoad(*function_, representation_, std::nullopt, true);
  rowsUpdated_ = {};
  pagesHere_ = true;
  int offset = 0;
  for (const QJsonObject &page : pages) {
    const auto next = takePage(page, offset);
    if (!next)
      break;
    offset = *next;
  }
  pagesHere_ = false;
  // Shown now, the rows the pages changed and no other.
  showChanges();
  const QRegion shown = std::exchange(rowsUpdated_, {});
  if (!shown.isEmpty())
    viewport()->repaint(shown);
  return shown;
}

void CodeText::readAheadOf(Address address, const QString &name) {
  // The pages of a whole text someone looks at say what a function's new
  // name makes of it.  Where they do not, or name data, whose name the
  // worker reads the text again for, the lines are made ready and no more.
  const auto renaming = showsAhead_ && function_ && isVisible() && complete() &&
                                !ahead_ && editMetadata_ && !pages_.isEmpty()
                            ? PagesRenaming::read(pages_, address, name)
                            : std::nullopt;
  if (!renaming || renaming->data()) {
    makeReadyFor(address, name,
                 ::neverd::limits::gui::kCodeViewLinesMadeReadyForRename);
    return;
  }
  // The rows of the viewport the name is written on are painted first, each
  // as its line is about to read; the pages are taken then, which paints
  // nothing where the text reads so.  A name that opens or closes a comment
  // colors the lines after it too, which taking the pages does.
  //
  // Where the text has names of its source's language, a line is colored by
  // how the text spells them, and a function's new name may be one: they are
  // read of the pages as the name leaves them, as taking the pages reads
  // them, before a line is colored.
  std::optional<QVector<QJsonObject>> renamed;
  if (!sourceNames_.isEmpty()) {
    renamed = renaming->pages();
    sourceNames_.clear();
    sourceNameIndex_.clear();
    for (const QJsonObject &page : std::as_const(*renamed))
      addSourceNames(page, PageBytes(page.value("text").toString()),
                     page.value("byte_offset").toInteger(-1));
  }
  makeReadyFor(address, name, std::numeric_limits<int>::max());
  QRegion shownAhead;
  if (!readyLines_.isEmpty() &&
      std::all_of(readyLines_.cbegin(), readyLines_.cend(),
                  [this](const ReadyLine &ready) {
                    return ready.commentAfter ==
                           lines_[ready.index].commentAfter;
                  })) {
    for (ReadyLine &ready : readyLines_)
      std::swap(lines_[ready.index].styled, ready.styled);
    ++linesStamp_;
    // The cursor of a line that grew shorter stands at its end, where taking
    // the pages puts it.
    if (cursorLine_ < lines_.size())
      cursorColumn_ =
          std::min(cursorColumn_, int(lines_[cursorLine_].styled.text.size()));
    rowsUpdated_ = {};
    updateView();
    showChanges();
    shownAhead = std::exchange(rowsUpdated_, {});
    if (!shownAhead.isEmpty())
      viewport()->repaint(shownAhead);
  }
  readyLines_.clear();
  Ahead ahead{address, name, pages_, false, std::nullopt};
  // A row painted ahead stands as the pages make it: none is painted twice.
  if (takePages(renamed ? *renamed : renaming->pages()).intersects(shownAhead))
    ++rowsShownTwice_;
  ahead_ = std::move(ahead);
  ++readsAhead_;
}

void CodeText::takeBack(Address address, const QString &name) {
  if (!ahead_ || ahead_->address != address || ahead_->name != name)
    return;
  // The worker refused the rename: the text reads as it did before, and is
  // read again where someone asked for that meanwhile.
  const Ahead ahead = *std::exchange(ahead_, std::nullopt);
  if (function_)
    (void)takePages(ahead.before);
  if (ahead.read && function_ && isVisible())
    load(*function_, representation_, ahead.options);
}

void CodeText::setSourceOptions(const QJsonObject &options) {
  if (function_ && CodeView::isSource(representation_))
    load(*function_, representation_, options);
}

QJsonObject CodeText::defaultSourceOptions() const {
  if (session_.format() == QLatin1String("Plugin"))
    return {};
  return SourceDefaults::options(representation_);
}

void CodeText::cancelTransformation() {
  if (loading_ && lines_.isEmpty() &&
      (sourceOptions_.value("symbolic").toBool() ||
       sourceOptions_.contains("interpreter_recovery")))
    showOrdinary([] { return tr("Cancelled"); });
  else
    cancel();
}

void CodeText::showOrdinary(std::function<QString()> why) {
  auto options = sourceOptions_;
  options.remove("symbolic");
  options.remove("interpreter_recovery");
  // An explicit cancellation must stop the transformation before loading its
  // ordinary replacement. Navigation alone keeps running analysis alive.
  cancel();
  load(*function_, representation_, options);
  // Pages arrive from the event loop, after this.
  statusNote_ = std::move(why);
}

void CodeText::makeReadyFor(Address address, const QString &name, int most) {
  readyLines_.clear();
  if (!isVisible() || !complete() || !editMetadata_ || lines_.isEmpty())
    return;
  const bool folding = library_.hasProjection();
  const int first = verticalScrollBar()->value();
  const int last = std::min(int(lines_.size()) - 1, first + visibleLines());
  // The places the viewport's lines link the address's name, in the text's
  // order.
  struct Place {
    int line, column, length;
  };
  QVector<Place> places;
  for (const EditName &edit : std::as_const(editNames_)) {
    if (edit.target.value("kind").toString() != QLatin1String("address") ||
        addressValue(edit.target.value("address")) != address)
      continue;
    const int at =
        folding ? library_.projectedPosition(edit.begin) : edit.begin;
    const int line =
        int(std::upper_bound(lineStarts_.cbegin(), lineStarts_.cend(), at) -
            lineStarts_.cbegin()) -
        1;
    if (line < first || line > last)
      continue;
    const int column = at - lineStarts_[line];
    const int length = edit.end - edit.begin;
    const QString &shown = lines_[line].styled.text;
    // The line shows the name where the source has it, not a fold's summary
    // over it.
    if (lines_[line].folded || column + length > shown.size() ||
        QStringView(shown).mid(column, length) !=
            QStringView(source_).mid(edit.begin, length))
      continue;
    places.append({line, column, length});
  }
  const QFont font = Theme::instance().codeFont();
  for (qsizetype from = 0; from < places.size() && readyLines_.size() < most;) {
    qsizetype to = from + 1;
    while (to < places.size() && places[to].line == places[from].line)
      ++to;
    const int index = places[from].line;
    // The last place first: each leaves the columns before it where they are.
    Line made;
    made.styled.text = lines_[index].styled.text;
    for (qsizetype place = to; place-- > from;)
      made.styled.text.replace(places[place].column, places[place].length,
                               name);
    from = to;
    if (made.styled.text == lines_[index].styled.text)
      continue;
    bool inComment = lines_[index].commentBefore;
    highlightLine(made, inComment);
    made.styled.layout(font, styleStamp_, codeColor);
    readyLines_.append({index, std::move(made.styled), inComment});
  }
}

void CodeText::requestFastPreview(quint64 serial) {
  QJsonObject payload{{"address", hexAddress(*function_)},
                      {"representation", CodeView::fastRepresentation()},
                      {"fast_preview", true},
                      {"offset", 0},
                      {"limit", pageLines_}};
  ownerFastRead_ = session_.read(
      QStringLiteral("decompile"), payload, this,
      [this, serial](const QJsonObject &page) {
        if (serial != serial_ || !ownerFastRead_)
          return;
        ownerFastRead_ = 0;
        if (!page.value("function_only").toBool() ||
            page.contains("left_out") ||
            page.value("text").toString().isEmpty())
          return;
        // Use the same projection as a first page with more to come. The
        // replica alone can complete the document or decline this function.
        appendPage(page, 0);
        rebuildLines(true);
        notice_ = [] { return tr("Fast preview · current function only"); };
        emit statusChanged();
      },
      [](const QString &, const QString &) {},
      QueryService::QuerySpec::Visible);
}

void CodeText::request(int offset, quint64 serial, bool refresh,
                       bool allowWholeSource, bool tryBoundedFast) {
  if (!function_)
    return;
  QJsonObject payload{{"address", hexAddress(*function_)},
                      {"representation", representation_},
                      {"source_options", sourceOptions_},
                      {"offset", offset},
                      {"limit", pageLines_}};
  const bool wholeSource =
      allowWholeSource && offset == 0 &&
      pageLines_ == ::neverd::limits::gui::kCodeViewPageLines &&
      CodeView::isSource(representation_);
  if (wholeSource)
    payload["whole_document_limit"] =
        ::neverd::limits::gui::kCodeViewWholeSourceLines;
  if (refresh)
    payload["refresh"] = true;
  const bool boundedFast = tryBoundedFast && !refresh &&
                           representation_ == CodeView::fastRepresentation() &&
                           session_.reportsBoundedFastView();
  if (boundedFast)
    payload["bounded_fast"] = true;
  const auto read = session_.read(
      QStringLiteral("decompile"), payload, this,
      [this, offset, serial, boundedFast](const QJsonObject &payload) {
        if (serial != serial_)
          return;
        if (boundedFast)
          ownerFastRead_ = 0;
        else
          cancelOwnerFastRead();
        if (const auto next = takePage(payload, offset))
          request(*next, serial, false, true, boundedFast);
      },
      [this, offset, serial, refresh, wholeSource,
       boundedFast](const QString &code, const QString &reason) {
        if (serial != serial_)
          return;
        if (boundedFast) {
          ownerFastRead_ = 0;
          if (code == QLatin1String("needs_full_fast_analysis")) {
            if (offset == 0 && lines_.isEmpty() &&
                session_.canPreviewFastView())
              requestFastPreview(serial);
            request(offset, serial, refresh, wholeSource, false);
            return;
          }
        } else
          cancelOwnerFastRead();
        if (code == QLatin1String("budget_exceeded") &&
            (wholeSource ||
             pageLines_ > ::neverd::limits::gui::kCodeViewPageLines)) {
          pageLines_ = ::neverd::limits::gui::kCodeViewPageLines;
          request(offset, serial, refresh, false, boundedFast);
          return;
        }
        if (representation_ == CodeView::fastRepresentation() &&
            code == QLatin1String("unsupported")) {
          loading_ = false;
          emit fastDeclined(reason);
          return;
        }
        showReadFailure(reason);
      },
      boundedFast ? QueryService::QuerySpec::Visible
                  : QueryService::QuerySpec::Normal);
  if (boundedFast)
    ownerFastRead_ = read;
}

void CodeText::showReadFailure(const QString &reason) {
  loading_ = false;
  pendingAddress_.reset();
  placeAfterLoad_.reset();
  selectAllAfterLoad_ = false;
  if (representation_ == CodeView::fastRepresentation() ||
      sdk::isAssemblyView(representation_.toStdString())) {
    // A skipped function or a failed page supersedes any preview, including
    // its instruction mappings. Leave the full read to the user.
    ++DocumentVersion;
    selectedAddress_.reset();
    clearPageData();
  } else if (refreshPages_) {
    refreshPages_.reset();
    interrupted_ = true;
    notice_ = [reason] {
      return tr("Could not refresh source: %1").arg(workerDiagnostic(reason));
    };
    emit statusChanged();
    return;
  } else if (!lines_.isEmpty() && sourceOptions_ != renderedOptions_) {
    sourceOptions_ = renderedOptions_;
    notice_ = [reason] {
      return tr("Transformation failed: %1").arg(workerDiagnostic(reason));
    };
    emit statusChanged();
    return;
  } else if (sourceOptions_.value("symbolic").toBool()) {
    // If simplification failed, keep the ordinary source available.
    showOrdinary([reason] {
      return tr("Transformation failed: %1").arg(workerDiagnostic(reason));
    });
    return;
  }
  // A refused function reads in no language and names nothing.
  editNames_.clear();
  editMetadata_ = true;
  sourceNames_.clear();
  sourceNameIndex_.clear();
  unread_ = 0;
  if (!pageLanguage_.isEmpty()) {
    pageLanguage_.clear();
    emit languageChanged();
  }
  lines_.clear();
  Line line;
  notice_ = [reason] { return workerDiagnostic(reason); };
  const auto message = notice_();
  line.styled.text = message;
  line.styled.spans = {{0, int(message.size()), Comment, std::nullopt}};
  lines_.append(std::move(line));
  ++linesStamp_;
  widestLine_ = message.size();
  updateRange();
  updateView();
  emit statusChanged();
}

std::optional<int> CodeText::takePage(const QJsonObject &payload, int offset) {
  if (offset == 0 && representation_ == CodeView::fastRepresentation()) {
    const auto mapping = payload.value("mapping_status").toString();
    if (mapping == QLatin1String("unsupported_architecture") ||
        mapping == QLatin1String("unsupported_representation")) {
      loading_ = false;
      emit fastDeclined(payload.value("reason").toString());
      return std::nullopt;
    }
    if (payload.contains("left_out")) {
      showReadFailure(tr("Fast skipped this function (%1). Turn off Fast for "
                         "full decompilation.")
                          .arg(payload.value("left_out").toString()));
      return std::nullopt;
    }
  }
  // appendPage at offset zero replaces all preview rows and mappings.
  // Keep a navigation request made during the wait, or the instruction
  // the user reached in the preview if it is mapped in both readings.
  const bool replacingPreview = offset == 0 && showsFastPreview();
  if (replacingPreview) {
    ++DocumentVersion;
    if (!pendingAddress_)
      pendingAddress_ = currentAddress();
    placeAfterLoad_ = currentPlace();
    anchor_.reset();
    cursorColumn_ = 0;
  }
  if (offset == 0 && payload.contains("recovery_report")) {
    RecoveryReport = payload.value("recovery_report").toObject();
    if (!payload.value("source_available").toBool()) {
      loading_ = false;
      interrupted_ = true;
      refreshPages_.reset();
      pendingAddress_.reset();
      placeAfterLoad_.reset();
      selectAllAfterLoad_ = false;
      sourceOptions_ = renderedOptions_;
      notice_ = [error = RecoveryReport.value("error")] {
        return tr("Recovery stopped: %1")
            .arg(error.toString(tr("No complete source was produced")));
      };
      emit statusChanged();
      return std::nullopt;
    }
  }
  const auto next = payload.value("next_offset");
  struct RefreshPlace {
    int cursor, top, horizontal;
    std::optional<int> anchor;
    QVector<EditName> names;
  };
  std::optional<RefreshPlace> refreshPlace;
  std::optional<QSignalBlocker> rowsBlocked, columnsBlocked;
  if (refreshPages_) {
    refreshPages_->append(payload);
    if (!next.isNull() && next.toInt() > offset) {
      return next.toInt();
    }
    // Take the latest place, including scrolling or a selection made
    // while the replacement was loading. No partial page is painted.
    const auto [cursor, anchor] = sourcePoints();
    refreshPlace =
        RefreshPlace{cursor,
                     lines_[std::clamp(verticalScrollBar()->value(), 0,
                                       int(lines_.size()) - 1)]
                         .sourceLine,
                     horizontalScrollBar()->value(), anchor, editNames_};
    foldAfterLoad_ = library_.libraryFolded();
    foldPreludeAfterLoad_ = library_.isFolded(PreludeRegion);
    foldEpilogueAfterLoad_ = library_.isFolded(EpilogueRegion);
    blocksAfterLoad_ = library_.foldedBlocks();
    blockStructureAfterLoad_ = library_.blockStructure();
    rowsBlocked.emplace(verticalScrollBar());
    columnsBlocked.emplace(horizontalScrollBar());
    auto pages = std::move(*refreshPages_);
    refreshPages_.reset();
    int pageOffset = 0;
    for (const auto &page : pages) {
      appendPage(page, pageOffset);
      pageOffset = page.value("next_offset").toInt();
    }
  } else {
    appendPage(payload, offset);
    if (!next.isNull() && next.toInt() > offset) {
      renderedOptions_ = sourceOptions_;
      // A page whose next is on its way shows meanwhile.
      if (!pagesHere_)
        rebuildLines(true);
      if (replacingPreview) {
        notice_ = [] { return tr("Decompiling…"); };
        emit statusChanged();
      }
      return next.toInt();
    }
  }
  renderedOptions_ = sourceOptions_;
  loading_ = false;
  complete_ = true;
  // The text shown before lent its rows to the pages that brought
  // them again.
  pageRowsBefore_.clear();
  {
    // Folding needs the whole function: regions span pages.  The
    // function and what of it is folded are projected once.
    const LibraryCodeView::Hold projection(library_);
    library_.setAssemblyATT(SourceDefaults::assemblyATT(session_.format()));
    library_.setStackLayoutVisible(!offersStackLayout() ||
                                   SourceDefaults::instance().stackLayout());
    library_.reset(source_, sourceRows_,
                   regionsValid_ ? foldRegions() : QJsonArray(), byteOffset_,
                   false, CodeView::isSource(representation_),
                   regionsValid_ && offersStackLayout()
                       ? pages_.front().value("frame_suffix").toObject()
                       : QJsonObject{},
                   regionsValid_ && offersStackLayout()
                       ? pages_.front().value("frame_alignment").toObject()
                       : QJsonObject{},
                   regionsValid_ && offersStackLayout()
                       ? pages_.front().value("frame_views").toObject()
                       : QJsonObject{});
    if (foldAfterLoad_)
      library_.setFolded(true);
    if (foldPreludeAfterLoad_)
      library_.setRegionFolded(PreludeRegion, true);
    if (foldEpilogueAfterLoad_)
      library_.setRegionFolded(EpilogueRegion, true);
    if (foldDetailsAfterLoad_)
      library_.setFoldedBlocks(library_.defaultDetailBlocks());
    else if (!blocksAfterLoad_.isEmpty() &&
             library_.blockStructure() == blockStructureAfterLoad_)
      library_.setFoldedBlocks(blocksAfterLoad_);
  }
  // Unfolded pages are already colored and mapped. Only a changed
  // projection requires rebuilding earlier lines.
  rebuildLines(!library_.anyFolded() && !library_.hasAssembly() &&
               !library_.compactStack());
  emit foldingChanged();
  if (refreshPlace && !lines_.isEmpty()) {
    // Local-name metadata tracks each occurrence across changes in
    // spelling length. Keep a selected identifier selected in full.
    auto oldNames = std::move(refreshPlace->names);
    auto newNames = editNames_;
    const auto byBegin = [](const EditName &a, const EditName &b) {
      return a.begin < b.begin;
    };
    std::sort(oldNames.begin(), oldNames.end(), byBegin);
    std::sort(newNames.begin(), newNames.end(), byBegin);
    const bool matching =
        oldNames.size() == newNames.size() &&
        std::equal(
            oldNames.cbegin(), oldNames.cend(), newNames.cbegin(),
            [](const EditName &a, const EditName &b) {
              return a.target.value("original") == b.target.value("original") &&
                     a.target.value("identity") == b.target.value("identity") &&
                     a.target.value("kind") == b.target.value("kind") &&
                     a.target.value("address") == b.target.value("address");
            });
    const auto mapped = [&](int position) {
      int shift = 0;
      if (matching)
        for (int i = 0; i < oldNames.size(); ++i) {
          const auto &oldName = oldNames[i];
          const auto &newName = newNames[i];
          if (position < oldName.begin)
            break;
          if (position < oldName.end)
            return newName.begin + std::min(position - oldName.begin,
                                            newName.end - newName.begin);
          shift = newName.end - oldName.end;
        }
      return position + shift;
    };
    const auto projected = [&](int original) {
      const int at = library_.hasProjection()
                         ? library_.projectedPosition(mapped(original))
                         : mapped(original);
      const int line = std::clamp(
          int(std::upper_bound(lineStarts_.cbegin(), lineStarts_.cend(), at) -
              lineStarts_.cbegin()) -
              1,
          0, int(lines_.size()) - 1);
      return std::pair{line, std::clamp(at - lineStarts_[line], 0,
                                        int(lines_[line].styled.text.size()))};
    };
    const auto cursor = projected(refreshPlace->cursor);
    cursorLine_ = cursor.first;
    cursorColumn_ = cursor.second;
    anchor_ = refreshPlace->anchor
                  ? std::optional(projected(*refreshPlace->anchor))
                  : std::nullopt;
    if (matching)
      for (int i = 0; i < oldNames.size(); ++i)
        if (highlight_ == oldNames[i].name) {
          highlight_ = newNames[i].name;
          break;
        }
    verticalScrollBar()->setValue(library_.hasProjection()
                                      ? library_.displayLine(refreshPlace->top)
                                      : refreshPlace->top);
    horizontalScrollBar()->setValue(refreshPlace->horizontal);
    placeAfterLoad_.reset();
  } else if (const auto place = std::exchange(placeAfterLoad_, {});
             place && !lines_.isEmpty()) {
    cursorLine_ = shownLine(place->cursorLine);
    cursorColumn_ = std::clamp(
        library_.projectedColumn(place->cursorLine, place->cursorColumn), 0,
        int(lines_[cursorLine_].styled.text.size()));
    verticalScrollBar()->setValue(shownLine(place->topLine));
  }
  notice_ = {};
  updatePageStatus();
  updateRange();
  updateView();
  if (const auto address = std::exchange(pendingAddress_, {}))
    selectAddress(*address);
  if (selectAllAfterLoad_)
    selectAll();
  emit statusChanged();
  return std::nullopt;
}

void CodeText::updatePageStatus() {
  // Loading, cancellation, errors and recovered documents own their own
  // messages. A finished native view already has the last page it needs.
  if (!complete() || pages_.isEmpty())
    return;
  const auto &payload = pages_.constLast();
  const auto mapping = payload.value("mapping_status").toString();
  // Fast pseudocode reads no analysis of the function.
  status_ = sdk::isAssemblyView(representation_.toStdString())
                ? (payload.value("partial").toBool()
                       ? tr("Partial assembly · read-only")
                       : tr("Inline assembly · read-only"))
            : representation_ == CodeView::fastRepresentation()
                ? tr("Fast pseudocode, for reading")
            : session_.metadata().value("analyzed").toBool()
                ? QString()
                : tr("Function-level analysis");
  if (mapping == QLatin1String("instruction_anchors"))
    status_ += (status_.isEmpty() ? QString() : QStringLiteral(" · ")) +
               tr("rows linked to instructions");
  if (unread_ > 0)
    status_ += (status_.isEmpty() ? QString() : QStringLiteral(" · ")) +
               tr("%n declarations shown as C", nullptr, unread_);
  if (payload.value("code_edits_stale").toBool())
    status_ +=
        QStringLiteral(" · ") +
        tr("Saved variable names belong to a different source rendering");
  if (!payload.value("stale_variable_types").toArray().isEmpty())
    status_ +=
        QStringLiteral(" · ") + tr("Saved variable types need review: "
                                   "the analysis or local types changed");
  for (const auto &edit : payload.value("variable_edit_results").toArray())
    if (!edit.toObject().value("applied").toBool()) {
      status_ += QStringLiteral(" · ") +
                 tr("Saved variable associations need review: ") +
                 edit.toObject().value("refusal").toString();
      break;
    }
  for (const auto &edit : payload.value("call_type_results").toArray())
    if (!edit.toObject().value("applied").toBool()) {
      status_ += QStringLiteral(" · ") +
                 tr("Saved call-site declaration needs review: ") +
                 edit.toObject().value("refusal").toString();
      break;
    }
  if (sourceOptions_.value("symbolic").toBool())
    status_ += QStringLiteral(" · ") + tr("Symbolic simplification");
  if (sourceOptions_.contains("interpreter_recovery"))
    status_ += QStringLiteral(" · ") +
               tr("Interpreter recovered · %1 blocks")
                   .arg(RecoveryReport.value("residualBlocks").toInteger());
  if (representation_ == QLatin1String("llvmc"))
    status_ += QStringLiteral(" · ") + sourceOptions_.value("llvm_optimization")
                                           .toString(QStringLiteral("O2"));
  if (statusNote_)
    status_ +=
        (status_.isEmpty() ? QString() : QStringLiteral(" · ")) + statusNote_();
}

void CodeText::appendPage(const QJsonObject &payload, int offset) {
  if (offset == 0) {
    library_.reset({}, {}, {});
    editNames_.clear();
    editMetadata_ = payload.contains("code_names");
    pages_.clear();
  }
  pages_.append(payload);
  const QString text = payload.value("text").toString();
  const qint64 pageOffset = payload.value("byte_offset").toInteger(-1);
  if (offset == 0) {
    source_.clear();
    sourceRows_.clear();
    assemblyLinks_.clear();
    assemblyDefinitions_.clear();
    rowLines_.clear();
    // The rows it read lend themselves to the pages that bring them again.
    pageRowsBefore_ = std::exchange(pageRows_, {});
    regions_ = payload.value("library_regions").toArray();
    regionsValid_ =
        payload.value("library_regions").isArray() && pageOffset >= 0;
    prelude_ = payload.value("prelude").toObject();
    epilogue_ = payload.value("epilogue").toObject();
    references_.clear();
    byteOffset_ = std::max<qint64>(0, pageOffset);
    sourceNames_.clear();
    sourceNameIndex_.clear();
    unread_ = int(payload.value("unread").toArray().size());
    const QString language = payload.value("dialect").toString();
    if (language != pageLanguage_) {
      pageLanguage_ = language;
      emit languageChanged();
    }
  } else if (regionsValid_ && pageOffset != byteOffset_ + sourceBytes_) {
    // Pages that do not continue each other cannot share byte offsets.
    regionsValid_ = false;
  }
  if (offset == 0) {
    sourceBytes_ = renderedChars_ = renderedRows_ = widestLine_ = 0;
    // The lines it showed lend the ones that read the same their layouts
    // (rebuildLines): a page read again after an edit changes few.
    if (!lines_.isEmpty())
      linesBefore_ = std::move(lines_);
    lines_.clear();
    lineStarts_.clear();
  }
  const int pageCharBase = source_.size();
  // Hovering an earlier page may already have indexed its declarations.
  declarations_.reset();
  source_ += text;
  // A name's bytes are in the page that holds its line.
  const PageBytes bytes(text);
  sourceBytes_ += bytes.size();
  if (!text.isEmpty() && !text.endsWith(QLatin1Char('\n'))) {
    source_ += QLatin1Char('\n');
    ++sourceBytes_;
  }
  {
    const QJsonArray given = payload.value("rows").toArray();
    PageRows rows;
    if (const qsizetype page = pageRows_.size();
        page < pageRowsBefore_.size() && pageRowsBefore_[page].given == given) {
      rows = std::move(pageRowsBefore_[page]);
      ++pageRowsKept_;
    } else {
      rows.given = given;
      for (const auto &row : given) {
        const QVariantMap read = row.toObject().toVariantMap();
        SourceRow line;
        line.line = read.value(QStringLiteral("line"), -1).toInt();
        // The projection reads a row that names no line as the first one's.
        line.projectedLine = read.value(QStringLiteral("line")).toInt();
        for (const auto &address :
             read.value(QStringLiteral("addresses")).toList())
          if (const auto parsed = parseAddress(address.toString()))
            line.addresses.append(*parsed);
        rows.read.append(read);
        rows.lines.append(std::move(line));
      }
    }
    // A reused page still contributes its links to this document. Never
    // infer destinations from immediates or label-like text in a comment.
    if (sdk::isAssemblyView(representation_.toStdString())) {
      for (const auto &value : std::as_const(rows.read)) {
        const auto row = value.toMap();
        const auto token = row.value(QStringLiteral("label")).toString();
        if (token.isEmpty())
          continue;
        const auto target =
            parseAddress(row.value(QStringLiteral("label_address")).toString());
        const int line = row.value(QStringLiteral("line"), -1).toInt();
        if (!target || line < 0)
          continue;
        assemblyLinks_.insert(line, AssemblyLink{token, *target});
        if (row.value(QStringLiteral("kind")) == QLatin1String("label"))
          assemblyDefinitions_.insert(*target, line);
      }
    }
    sourceRows_ += rows.read;
    rowLines_ += rows.lines;
    pageRows_.append(std::move(rows));
  }
  for (const auto &value : payload.value("references").toArray()) {
    const auto reference = value.toObject();
    const auto line = reference.value("line").toInteger(-1);
    const auto address = addressValue(reference.value("address"));
    const QString name = reference.value("name").toString();
    if (line >= 0 && line < std::numeric_limits<int>::max() && address &&
        !name.isEmpty())
      references_[int(line)].append({name, *address});
  }
  for (const auto &value : payload.value("code_names").toArray()) {
    const auto name = value.toObject();
    const auto begin = name.value("begin_byte").toInteger(-1) - pageOffset;
    const auto end = name.value("end_byte").toInteger(-1) - pageOffset;
    if (begin >= 0 && end > begin && end <= bytes.size()) {
      const int first = bytes.charsBefore(begin);
      const int last = bytes.charsBefore(end);
      editNames_.push_back({pageCharBase + first, pageCharBase + last, name,
                            bytes.spelled(begin, end - begin)});
    }
  }
  addSourceNames(payload, bytes, pageOffset);
}

void CodeText::addSourceNames(const QJsonObject &payload,
                              const PageBytes &bytes, qint64 pageOffset) {
  bool namesAdded = false;
  for (const auto &value : payload.value("source_names").toArray()) {
    const auto name = value.toObject();
    const qint64 begin = name.value("begin_byte").toInteger(-1) - pageOffset;
    const qint64 end = name.value("end_byte").toInteger(-1) - pageOffset;
    if (pageOffset < 0 || begin < 0 || end <= begin || end > bytes.size())
      continue;
    const QString spelled = bytes.spelled(begin, end - begin);
    if (spelled.isEmpty() || sourceNames_.contains(spelled))
      continue;
    sourceNames_.insert(spelled, {name.value("identifier").toString(),
                                  name.value("symbol").toString(),
                                  addressValue(name.value("address"))});
    auto &bucket = sourceNameIndex_[spelled.at(0)];
    bucket.append(spelled);
    namesAdded = true;
  }
  if (namesAdded)
    for (auto &bucket : sourceNameIndex_)
      std::sort(bucket.begin(), bucket.end(),
                [](const QString &a, const QString &b) {
                  return a.size() > b.size();
                });
}

QString CodeText::language() const {
  switch (dialectOf(representation_, pageLanguage_)) {
  case Dialect::C:
    return QStringLiteral("c");
  case Dialect::Cpp:
    return QStringLiteral("cpp");
  case Dialect::Rust:
    return QStringLiteral("rust");
  case Dialect::Go:
    return QStringLiteral("go");
  case Dialect::Java:
  case Dialect::JavaScript:
  case Dialect::Markup:
  case Dialect::Python:
  case Dialect::Lua:
    return pageLanguage_;
  default:
    return {};
  }
}

int CodeText::sourceNameLength(const QString &text, int position) const {
  const auto bucket = sourceNameIndex_.constFind(text.at(position));
  if (bucket == sourceNameIndex_.cend())
    return 0;
  // A name starts and ends where identifiers do, so `core::fmt::write` is
  // not found inside `xcore::fmt::writer`.
  const auto joins = [](QChar c) {
    return identifierPart(c) || c == QLatin1Char(':') ||
           c == QLatin1Char('.') || c == QLatin1Char('/');
  };
  if (position > 0 && joins(text.at(position - 1)))
    return 0;
  for (const QString &name : *bucket) {
    const int end = position + int(name.size());
    if (end <= text.size() &&
        QStringView(text).mid(position, name.size()) == name &&
        (end == text.size() || !identifierPart(text.at(end))))
      return int(name.size());
  }
  return 0;
}

std::optional<std::pair<QString, CodeText::SourceName>>
CodeText::sourceNameAt(int line, int column) const {
  if (line < 0 || line >= lines_.size() || sourceNames_.isEmpty())
    return std::nullopt;
  const auto &styled = lines_[line].styled;
  for (const auto &span : styled.spans) {
    if (span.role != Function || column < span.start ||
        column >= span.start + span.length)
      continue;
    const QString spelled = styled.text.mid(span.start, span.length);
    if (const auto found = sourceNames_.constFind(spelled);
        found != sourceNames_.cend())
      return std::pair{spelled, *found};
  }
  return std::nullopt;
}

QString CodeText::preludeCaption() const {
  const int lines = prelude_.value("lines").toInt();
  return dialectOf(representation_, pageLanguage_) == Dialect::LLVM
             ? tr("%n lines of declarations", nullptr, lines)
             : tr("%n lines of includes and declarations", nullptr, lines);
}

QString CodeText::epilogueCaption() const {
  return tr("%n lines of attributes and metadata", nullptr,
            epilogue_.value("lines").toInt());
}

void CodeText::retranslatePage() {
  updatePageStatus();
  if (!complete() || !regionsValid_ ||
      (prelude_.isEmpty() && epilogue_.isEmpty()))
    return;
  // These two captions are ours. Leave worker names, source text and
  // expanded sections intact. Only a visible summary moves source points.
  const auto apply = [this] {
    const LibraryCodeView::Hold projection(library_);
    if (!prelude_.isEmpty())
      library_.setSectionCaption(PreludeRegion, preludeCaption());
    if (!epilogue_.isEmpty())
      library_.setSectionCaption(EpilogueRegion, epilogueCaption());
  };
  if (preludeFolded() || epilogueFolded())
    changeProjection(apply);
  else
    apply();
}

QJsonArray CodeText::foldRegions() const {
  QJsonArray regions = regions_;
  // The prelude folds to its summary line, the newline before the
  // definition kept.
  const qint64 lines = prelude_.value("lines").toInteger(-1);
  const qint64 end = prelude_.value("end_byte").toInteger(-1);
  if (lines > 0 && end > byteOffset_ + 1)
    regions.append(QJsonObject{
        {"id", PreludeRegion},
        {"kind", PreludeRegion},
        {"display_name", preludeCaption()},
        {"foldable", true},
        {"mapping_status", "mapped"},
        {"spans", QJsonArray{QJsonObject{{"begin_byte", byteOffset_},
                                         {"end_byte", end - 1}}}}});
  // The epilogue folds to its summary line too, the final newline kept.
  const qint64 tail = epilogue_.value("lines").toInteger(-1);
  const qint64 begin = epilogue_.value("begin_byte").toInteger(-1);
  const qint64 last = byteOffset_ + sourceBytes_ - 1;
  if (tail > 0 && begin >= byteOffset_ && begin < last)
    regions.append(QJsonObject{
        {"id", EpilogueRegion},
        {"kind", EpilogueRegion},
        {"display_name", epilogueCaption()},
        {"foldable", true},
        {"mapping_status", "mapped"},
        {"spans",
         QJsonArray{QJsonObject{{"begin_byte", begin}, {"end_byte", last}}}}});
  return regions;
}

void CodeText::rebuildLines(bool append) {
  const bool folding = (!loading_ || refreshPages_) && library_.hasProjection();
  const QString display = folding ? library_.text() : source_;
  const int previousLine = cursorLine_;
  if (!append) {
    // The lines it showed lend the ones that read the same their layouts,
    // below: a fold, or a page read again, changes few.
    if (linesBefore_.isEmpty()) {
      linesBefore_ = std::move(lines_);
    } else {
      // The lines of a first page, shown while the rest was on its way,
      // give back the layouts they took: the whole text's lines take them.
      const auto count = std::min(linesBefore_.size(), lines_.size());
      for (qsizetype i = 0; i < count; ++i)
        linesBefore_[i].styled.adoptLayout(lines_[i].styled);
    }
    lines_.clear();
    lineStarts_.clear();
    inComment_ = false;
    renderedChars_ = renderedRows_ = widestLine_ = 0;
  }
  int start = renderedChars_;
  const int firstNewLine = lines_.size();
  const bool addressLabels = labelsNameAddresses();
  // A line colored among no source names is colored by its text, its dialect
  // and the comment open where it begins alone.  One that reads as the lent
  // line in its place, which was colored so in this dialect with a comment
  // open or not as here, takes that line's spans.
  const qint8 coloring = sourceNames_.isEmpty()
                             ? qint8(dialectOf(representation_, pageLanguage_))
                             : Line::ColoredOtherwise;
  while (start < display.size()) {
    int end = int(display.indexOf(QLatin1Char('\n'), start));
    if (end < 0)
      end = int(display.size());
    Line line;
    line.styled.text = display.mid(start, end - start);
    // A label's row is the block it labels, though the rows the engine maps
    // may give it the instruction of a statement around it.
    if (addressLabels)
      if (const auto label = labelDefinition(line.styled.text)) {
        line.label = true;
        line.addresses = {label->second};
      }
    widestLine_ = std::max(widestLine_, int(line.styled.text.size()));
    line.commentBefore = inComment_;
    if (const Line *lent = coloring != Line::ColoredOtherwise &&
                                   lines_.size() < linesBefore_.size()
                               ? &std::as_const(linesBefore_)[lines_.size()]
                               : nullptr;
        lent && lent->coloredIn == coloring &&
        lent->commentBefore == inComment_ &&
        lent->styled.text == line.styled.text) {
      line.styled.spans = lent->styled.spans;
      inComment_ = lent->commentAfter;
      ++spansKept_;
    } else {
      highlightLine(line, inComment_);
    }
    line.commentAfter = inComment_;
    line.coloredIn = coloring;
    lines_.append(std::move(line));
    lineStarts_.append(start);
    start = end + 1;
  }
  // A row's instructions go to the line that shows it: its own, or under
  // folds the one the projection moves it to, which hides the rows of a
  // folded block.  The rows the lines already took are those before
  // renderedRows_ of the ones that show.
  int shown = 0;
  const bool assembly = sdk::isAssemblyView(representation_.toStdString());
  for (const SourceRow &row : std::as_const(rowLines_)) {
    int count = 1;
    const int index =
        folding ? library_.mappedLine(row.projectedLine, &count) : row.line;
    if (folding && index < 0)
      continue;
    if (shown++ < renderedRows_)
      continue;
    if (index < 0 || index >= lines_.size())
      continue;
    if (assembly && count == 1) {
      const auto link = assemblyLinks_.constFind(row.line);
      if (!row.addresses.isEmpty() || link != assemblyLinks_.cend()) {
        auto &line = lines_[index];
        highlightAssembly(line.styled, link == assemblyLinks_.cend()
                                           ? QStringView()
                                           : QStringView(link->token));
        line.coloredIn = Line::ColoredOtherwise;
      }
    }
    for (int i = 0; i < count && index + i < lines_.size(); ++i)
      if (!lines_[index + i].label)
        lines_[index + i].addresses += row.addresses;
  }
  renderedChars_ = display.size();
  renderedRows_ = shown;
  for (int i = append && !folding ? firstNewLine : 0; i < lines_.size(); ++i) {
    lines_[i].sourceLine = folding ? library_.sourceLineAt(lineStarts_[i]) : i;
    lines_[i].block.clear();
    lines_[i].blockFolded = false;
  }
  if (folding)
    for (const auto &block : library_.blocks())
      if (block.line >= 0 && block.line < lines_.size()) {
        lines_[block.line].block = block.id;
        lines_[block.line].blockFolded = block.folded;
      }
  // The includes and declarations above the definition, and an LLVM view's
  // attributes and metadata below it, fold from the gutter as a block does:
  // a click on the triangle opens the summary and folds the open lines
  // back, on their first line.
  if (folding) {
    const auto markRegion = [this](const char *id, int sourceLine) {
      const int line = library_.displayLine(sourceLine);
      if (line < 0 || line >= lines_.size() || !lines_[line].block.isEmpty())
        return;
      lines_[line].block = QString::fromLatin1(id);
      lines_[line].blockFolded = library_.isFolded(QLatin1String(id));
    };
    if (hasPrelude())
      markRegion(PreludeRegion, 0);
    if (hasEpilogue())
      markRegion(EpilogueRegion, epilogueLine());
  }
  if (folding)
    for (const auto &[begin, end] : library_.foldedRanges()) {
      auto it =
          std::upper_bound(lineStarts_.cbegin(), lineStarts_.cend(), begin);
      const int index = int(it - lineStarts_.cbegin()) - 1;
      if (index < 0 || index >= lines_.size())
        continue;
      auto &line = lines_[index];
      line.folded = true;
      const int column = begin - lineStarts_[index];
      const int length =
          std::min(end, int(lineStarts_[index] + line.styled.text.size())) -
          begin;
      // Only the summary, including its ellipsis, shares the gutter arrow's
      // ink. Real comments and the code before an inline fold keep theirs.
      QVector<StyledSpan> spans;
      for (const auto &span : line.styled.spans)
        if (span.start + span.length <= column || span.start >= column + length)
          spans.append(span);
      spans.append({column, length, FoldSummary, std::nullopt});
      std::sort(spans.begin(), spans.end(),
                [](const StyledSpan &a, const StyledSpan &b) {
                  return a.start < b.start;
                });
      line.styled.spans = spans;
      line.coloredIn = Line::ColoredOtherwise;
    }
  // A line that reads as the one in its place did keeps the layout built for
  // that one; where lines came or went, as the one as far from the end.
  if (!linesBefore_.isEmpty()) {
    const auto count = std::min(linesBefore_.size(), lines_.size());
    for (qsizetype i = 0; i < count; ++i)
      layoutsKept_ += lines_[i].styled.adoptLayout(linesBefore_[i].styled);
    // Whole: the rest of what it showed is let go of.
    if (!loading_ || refreshPages_) {
      for (qsizetype i = 1; i <= count; ++i)
        layoutsKept_ += lines_[lines_.size() - i].styled.adoptLayout(
            linesBefore_[linesBefore_.size() - i].styled);
      linesBefore_.clear();
    }
  }
  // A line a rename wrote takes the layout made ready for it, where it reads
  // as the rename was read to write it.
  for (ReadyLine &ready : readyLines_)
    if (ready.index < lines_.size())
      readyLinesTaken_ += lines_[ready.index].styled.adoptLayout(ready.styled);
  if (!loading_ || refreshPages_)
    readyLines_.clear();
  const int lastSourceLine =
      lines_.isEmpty() ? 1 : lines_.back().sourceLine + firstDisplayedLine_;
  gutterChars_ = std::max(3, int(QString::number(lastSourceLine).size()));
  cursorLine_ =
      std::clamp(previousLine, 0, std::max(0, int(lines_.size()) - 1));
  ++linesStamp_;
  updateRange();
  updateMouseCursor(viewport()->mapFromGlobal(QCursor::pos()));
  updateView();
}

int CodeText::displayPosition(int line, int column) const {
  if (line < 0 || line >= lineStarts_.size())
    return 0;
  return lineStarts_[line] + column;
}

QString CodeText::regionAt(const QPoint &position) const {
  if (!library_.anyFolded())
    return {};
  const int line = lineAt(position.y());
  if (line < 0 || line >= lines_.size() || !lines_[line].folded)
    return {};
  return library_.regionAt(displayPosition(line, columnAt(line, position.x())));
}

QString CodeText::blockAt(const QPoint &position) const {
  const int line = lineAt(position.y());
  const int left = ::neverd::limits::gui_config::kCodeViewMargin +
                   int((gutterChars_ + 0.5) * charWidth_);
  const int right = ::neverd::limits::gui_config::kCodeViewMargin +
                    int((gutterChars_ + 2) * charWidth_);
  return line >= 0 && line < lines_.size() && position.x() >= left &&
                 position.x() < right
             ? lines_[line].block
             : QString();
}

void CodeText::updateMouseCursor(const QPoint &position) {
  const bool clickable =
      (!loading_ || refreshPages_) && !selecting_ &&
      viewport()->rect().contains(position) &&
      (!blockAt(position).isEmpty() || !regionAt(position).isEmpty());
  const auto shape = clickable ? Qt::PointingHandCursor : Qt::IBeamCursor;
  if (viewport()->cursor().shape() != shape)
    viewport()->setCursor(shape);
}

bool CodeText::viewportEvent(QEvent *event) {
  if (event->type() == QEvent::Enter) {
    updateMouseCursor(viewport()->mapFromGlobal(QCursor::pos()));
  } else if (event->type() == QEvent::Leave) {
    viewport()->setCursor(Qt::IBeamCursor);
    ++hintSerial_;
    hintRect_ = {};
  }
  return QAbstractScrollArea::viewportEvent(event);
}

bool CodeText::offersStackLayout() const {
  const auto dialect = dialectOf(representation_, pageLanguage_);
  return function_ && CodeView::isSource(representation_) &&
         (dialect == Dialect::C || dialect == Dialect::Cpp);
}

bool CodeText::stackLayoutVisible() const {
  return library_.hasStackLayout() ? !library_.compactStack()
                                   : SourceDefaults::instance().stackLayout();
}

bool CodeText::revealStackRange(int begin, int end) {
  if (!library_.hidesStackRange(begin, end))
    return false;
  library_.setStackLayoutVisible(true);
  return true;
}

void CodeText::setRegionFolded(const QString &id, bool folded) {
  if (!library_.hasRegion(id) || library_.isFolded(id) == folded)
    return;
  changeProjection([&] { library_.setRegionFolded(id, folded); });
}

std::pair<int, std::optional<int>> CodeText::sourcePoints() const {
  const int cursor = displayPosition(cursorLine_, cursorColumn_);
  const auto anchor =
      anchor_ ? std::optional(displayPosition(anchor_->first, anchor_->second))
              : std::nullopt;
  if (!library_.hasProjection())
    return {cursor, anchor};
  if (!anchor)
    return {library_.originalPosition(cursor), std::nullopt};
  return {library_.originalPosition(cursor, cursor > *anchor),
          library_.originalPosition(*anchor, *anchor > cursor)};
}

void CodeText::changeProjection(const std::function<void()> &change) {
  const auto [cursor, anchor] = sourcePoints();
  const int top = library_.originalPosition(
      displayPosition(verticalScrollBar()->value(), 0));
  change();
  rebuildLines();
  auto projected = [this](int original) {
    const int position = library_.projectedPosition(original);
    const auto next =
        std::upper_bound(lineStarts_.cbegin(), lineStarts_.cend(), position);
    const int line = std::max(0, int(next - lineStarts_.cbegin()) - 1);
    return std::pair{line, std::clamp(position - lineStarts_[line], 0,
                                      int(lines_[line].styled.text.size()))};
  };
  if (!lines_.isEmpty()) {
    const auto at = projected(cursor);
    cursorLine_ = at.first;
    cursorColumn_ = at.second;
    anchor_ = anchor ? std::optional(projected(*anchor)) : std::nullopt;
    verticalScrollBar()->setValue(projected(top).first);
  }
  marked_.clear();
  if (selectedAddress_ && !lines_.isEmpty() &&
      lines_[cursorLine_].addresses.contains(*selectedAddress_)) {
    for (int row = 0; row < lines_.size(); ++row)
      if (lines_[row].addresses.contains(*selectedAddress_))
        marked_.append(row);
  } else {
    selectedAddress_.reset();
  }
  updateView();
  emit foldingChanged();
}

bool CodeText::setCurrentBlockFolded(bool folded) {
  if ((loading_ && !refreshPages_) || cursorLine_ < 0 ||
      cursorLine_ >= lines_.size())
    return false;
  const auto id =
      !lines_[cursorLine_].block.isEmpty()
          ? lines_[cursorLine_].block
          : library_.blockAt(displayPosition(cursorLine_, cursorColumn_));
  if (id.isEmpty())
    return false;
  setRegionFolded(id, folded);
  return true;
}

void CodeText::setFolded(bool folded) {
  library_.setFolded(folded);
  rebuildLines();
  emit foldingChanged();
}

bool CodeText::event(QEvent *event) {
  // The text keeps Ctrl+A for itself, as IDA's text panes do, whatever a
  // window-wide command takes the key for.
  if (event->type() == QEvent::ShortcutOverride &&
      static_cast<QKeyEvent *>(event)->matches(QKeySequence::SelectAll)) {
    event->accept();
    return true;
  }
  // Return normally belongs to the window's Jump to operand action. Keep
  // it in this pane only on a local assembly label with a known definition.
  if (!assemblyLinks_.isEmpty() && (event->type() == QEvent::ShortcutOverride ||
                                    event->type() == QEvent::KeyPress)) {
    const auto *key = static_cast<QKeyEvent *>(event);
    if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
        !(key->modifiers() & ~Qt::KeypadModifier)) {
      const auto token = currentToken();
      if (event->type() == QEvent::ShortcutOverride
              ? addressLabel(token).has_value()
              : activateLabel(token)) {
        event->accept();
        return true;
      }
    }
  }
  // A window switch or popup during a drag takes the release with it.
  if (event->type() == QEvent::FocusOut || event->type() == QEvent::Hide) {
    dragScroll_.stop();
    selecting_ = false;
  }
  // The text cursor shows with the focus alone.  The viewport is opaque, and
  // no update of the area around it paints it.
  if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)
    updateView();
  if (event->type() == QEvent::ToolTip) {
    auto *help = static_cast<QHelpEvent *>(event);
    const QPoint local = viewport()->mapFrom(this, help->pos());
    // A new rest of the mouse drops the hint still on its way.
    ++hintSerial_;
    hintRect_ = {};
    if (const QString id = blockAt(local); !id.isEmpty()) {
      QToolTip::showText(
          help->globalPos(),
          library_.isFolded(id)
              ? tr("Expand block (%1)")
                    .arg(QKeySequence(Qt::CTRL | Qt::SHIFT |
                                      Qt::Key_BracketRight)
                             .toString(QKeySequence::NativeText))
              : tr("Collapse block (%1)")
                    .arg(
                        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft)
                            .toString(QKeySequence::NativeText)),
          this);
      return true;
    }
    if (const QString id = regionAt(local); !id.isEmpty()) {
      for (const auto &value : library_.regions()) {
        const auto region = value.toMap();
        if (region.value(QStringLiteral("id")).toString() != id)
          continue;
        const bool llvm =
            dialectOf(representation_, pageLanguage_) == Dialect::LLVM;
        QToolTip::showText(
            help->globalPos(),
            id == QLatin1String(PreludeRegion) && llvm
                ? tr("The target, types, globals and functions this function "
                     "refers to; click to show them, Keypad - to fold them "
                     "again.")
            : id == QLatin1String(PreludeRegion)
                ? tr("The includes, support types and declarations this code "
                     "compiles with; click to show them, Keypad - to fold "
                     "them again.")
            : id == QLatin1String(EpilogueRegion)
                ? tr("The attribute groups and metadata this function uses; "
                     "click to show them, Keypad - to fold them again.")
            : region.value(QStringLiteral("kind")) == "source-block"
                ? tr("Expand block (%1)")
                      .arg(QKeySequence(Qt::CTRL | Qt::SHIFT |
                                        Qt::Key_BracketRight)
                               .toString(QKeySequence::NativeText))
                : tr("%1\nRecognized library operation; click to show its "
                     "code.")
                      .arg(region.value(QStringLiteral("display_name"))
                               .toString()),
            this);
        return true;
      }
    }
    // Operand constraints belong to the compiler template, not the
    // instruction spelling. Keep that template available on hover.
    if (const int line = lineAt(local.y());
        complete() && line >= 0 && line < lines_.size()) {
      const auto raw = library_.assemblySource(
          displayPosition(line, columnAt(line, local.x())));
      if (!raw.isEmpty()) {
        QToolTip::showText(help->globalPos(),
                           tr("Original source:\n%1").arg(raw.toString()),
                           this);
        return true;
      }
    }
    // A source name shows the C identifier and the symbol it reads.
    if (const int line = lineAt(local.y()); line >= 0 && line < lines_.size())
      if (const auto name = sourceNameAt(line, columnAt(line, local.x()))) {
        QString text = tr("C: %1").arg(name->second.identifier);
        if (!name->second.symbol.isEmpty() &&
            name->second.symbol != name->first)
          text += QLatin1Char('\n') + name->second.symbol;
        QToolTip::showText(help->globalPos(), text, this);
        return true;
      }
    // A global of LLVM IR says what it is and where it goes.
    if (const int line = lineAt(local.y()); line >= 0 && line < lines_.size())
      if (const QString text = globalHoverText(line, columnAt(line, local.x()));
          !text.isEmpty()) {
        QToolTip::showText(help->globalPos(), text, this);
        return true;
      }
    // A type, macro or inline helper shows its declaration.
    if (const int line = lineAt(local.y()); line >= 0 && line < lines_.size())
      if (const QString token = tokenAt(line, columnAt(line, local.x()));
          !token.isEmpty())
        if (const auto declared = declarationLine(token)) {
          const auto text = QStringView(source_)
                                .split(QLatin1Char('\n'))
                                .at(*declared)
                                .trimmed();
          // A global of LLVM IR goes first to what the binary names so.
          const bool global =
              dialectOf(representation_, pageLanguage_) == Dialect::LLVM &&
              token.startsWith(QLatin1Char('@'));
          QToolTip::showText(
              help->globalPos(),
              global ? text.toString()
                     : tr("%1\nDouble-click to go to the declaration.")
                           .arg(text.toString()),
              this);
          return true;
        } else if (const auto linked = declarations().linked.constFind(token);
                   linked != declarations().linked.cend()) {
          // Its declaration names the symbol and the demangled signature.
          QToolTip::showText(help->globalPos(),
                             QStringView(source_)
                                 .split(QLatin1Char('\n'))
                                 .at(linked->first)
                                 .trimmed()
                                 .toString(),
                             this);
          return true;
        }
    QToolTip::hideText();
    // A function's name shows its type and where its arguments go.
    if (const int line = lineAt(local.y()); line >= 0 && line < lines_.size())
      if (hintFunction(line, columnAt(line, local.x()), help->globalPos()))
        return true;
    event->ignore();
    return true;
  }
  return QAbstractScrollArea::event(event);
}

bool CodeText::hintFunction(int line, int column,
                            const QPoint &globalPosition) {
  if (!function_ || !session_.typesFunctions() ||
      !sourceDialect(dialectOf(representation_, pageLanguage_)))
    return false;
  // A name the code calls; a member an object calls is not the binary's.
  const auto &styled = lines_[line].styled;
  const auto [begin, end] = tokenRange(styled.text, column, tokenDots());
  const auto *span = styled.spanAt(begin);
  const QStringView before = QStringView(styled.text).left(begin);
  if (begin == end || !span || span->role != Function ||
      before.endsWith(u'.') || before.endsWith(u"->"))
    return false;
  const QString token = styled.text.mid(begin, end - begin);
  const QString query = linkedSymbol(token).value_or(token);
  // The hint goes once the mouse leaves the name.
  auto &layout =
      styled.layout(Theme::instance().codeFont(), styleStamp_, codeColor);
  if (!layout.lineCount())
    return false;
  const QTextLine text = layout.lineAt(0);
  const int top = (line - verticalScrollBar()->value()) * lineHeight_;
  const QRect rect(QPoint(textLeft() + qFloor(text.cursorToX(begin)), top),
                   QPoint(textLeft() + qCeil(text.cursorToX(end)) - 1,
                          top + lineHeight_ - 1));
  hintRect_ = rect;
  const auto show = [this, rect, globalPosition](const QString &hint) {
    if (!hint.isEmpty())
      QToolTip::showText(globalPosition, hint, viewport(), rect);
  };
  if (hintsVersion_ != DocumentVersion) {
    functionHints_.clear();
    hintsVersion_ = DocumentVersion;
  }
  if (const auto known = functionHints_.constFind(query);
      known != functionHints_.cend()) {
    show(*known);
    return true;
  }
  // The name resolves as a double-click resolves it. Only an import's thunk
  // has a hint: its type is the library's, read at once, while a function of
  // the image is typed only by decompiling it, which can hold the worker for
  // seconds and with it the next jump; a hover must not.
  const quint64 serial = hintSerial_, document = DocumentVersion;
  const auto keep = [this, query, document](const QString &hint) {
    if (document == DocumentVersion)
      functionHints_.insert(query, hint);
  };
  const auto none = [keep](const QString &, const QString &) { keep({}); };
  session_.read(
      QStringLiteral("resolve"), {{"query", query}}, this,
      [this, serial, document, show, keep, none](const QJsonObject &payload) {
        const auto address = addressValue(payload.value("address"));
        if (!address || !payload.value("import").toBool() ||
            addressValue(payload.value("function_address")) != address) {
          keep({});
          return;
        }
        session_.read(
            QStringLiteral("function_type"),
            {{"address", hexAddress(*address)}}, this,
            [this, serial, document, show, keep](const QJsonObject &type) {
              const QString hint = functionHint(type);
              keep(hint);
              if (serial == hintSerial_ && document == DocumentVersion)
                show(hint);
            },
            none);
      },
      none);
  return true;
}

void CodeText::highlightLine(Line &line, bool &inComment) const {
  const Dialect dialect = dialectOf(representation_, pageLanguage_);
  const bool source = sourceDialect(dialect);
  const QString &s = line.styled.text;
  auto &spans = line.styled.spans;
  spans.clear();
  const auto add = [&](int start, int end, int role) {
    if (end > start)
      spans.append({start, end - start, role, std::nullopt});
  };
  int i = 0;
  const int n = int(s.size());
  const bool slashComments =
      source && dialect != Dialect::Lua && dialect != Dialect::Python;
  if (slashComments && dialect != Dialect::Java &&
      dialect != Dialect::JavaScript && dialect != Dialect::Markup &&
      !inComment) {
    int first = 0;
    while (first < n && s.at(first).isSpace())
      ++first;
    if (first < n && s.at(first) == QLatin1Char('#')) {
      add(first, n, Preprocessor);
      return;
    }
  }
  while (i < n) {
    const QChar c = s.at(i);
    if (inComment) {
      const int end = int(s.indexOf(QStringLiteral("*/"), i));
      if (end < 0) {
        add(i, n, Comment);
        return;
      }
      // The engine publishes the exact virtual target as a source name.
      // Keep its annotation navigable while ordinary comment text stays inert.
      const QString prefix = QStringLiteral("/* virtual ");
      const int nameStart = i + int(prefix.size());
      const int length = s.mid(i, prefix.size()) == prefix && nameStart < end
                             ? sourceNameLength(s, nameStart)
                             : 0;
      if (length && nameStart + length < end &&
          QStringView(s).mid(nameStart + length).startsWith(u" [slot +0x")) {
        add(i, nameStart, Comment);
        const auto name = sourceNames_.value(s.mid(nameStart, length));
        spans.append({nameStart, length, Function, name.address});
        add(nameStart + length, end + 2, Comment);
      } else {
        add(i, end + 2, Comment);
      }
      i = end + 2;
      inComment = false;
      continue;
    }
    if ((dialect == Dialect::Python && c == QLatin1Char('#')) ||
        (dialect == Dialect::Lua && c == QLatin1Char('-') && i + 1 < n &&
         s.at(i + 1) == QLatin1Char('-')) ||
        (slashComments && c == QLatin1Char('/') && i + 1 < n &&
         s.at(i + 1) == QLatin1Char('/'))) {
      add(i, n, Comment);
      return;
    }
    if (slashComments && c == QLatin1Char('/') && i + 1 < n &&
        s.at(i + 1) == QLatin1Char('*')) {
      inComment = true;
      continue;
    }
    if (!source && c == QLatin1Char(';')) {
      add(i, n, Comment);
      return;
    }
    // A Rust label, `'switch1`, is not a character literal.
    if (dialect == Dialect::Rust && c == QLatin1Char('\'') && i + 1 < n &&
        identifierStart(s.at(i + 1))) {
      int j = i + 2;
      while (j < n && identifierPart(s.at(j)))
        ++j;
      if (j >= n || s.at(j) != QLatin1Char('\'')) {
        add(i, j, Constant);
        i = j;
        continue;
      }
    }
    // A source name, `core::fmt::write`, is one name.
    if (!sourceNames_.isEmpty() && source) {
      if (const int length = sourceNameLength(s, i)) {
        const auto name = sourceNames_.value(s.mid(i, length));
        spans.append({i, length, Function, name.address});
        i += length;
        continue;
      }
    }
    if (c == QLatin1Char('"') || (source && c == QLatin1Char('\'')) ||
        (dialect == Dialect::JavaScript && c == QLatin1Char('\x60'))) {
      int j = i + 1;
      while (j < n && s.at(j) != c) {
        if (s.at(j) == QLatin1Char('\\'))
          ++j;
        ++j;
      }
      add(i, std::min(n, j + 1), String);
      i = std::min(n, j + 1);
      continue;
    }
    if (c.isDigit()) {
      int j = i + 1;
      while (j < n &&
             (s.at(j).isLetterOrNumber() || s.at(j) == QLatin1Char('.') ||
              s.at(j) == QLatin1Char('_')))
        ++j;
      add(i, j, Number);
      i = j;
      continue;
    }
    const bool sigil = dialect == Dialect::LLVM &&
                       (c == QLatin1Char('%') || c == QLatin1Char('@'));
    if (identifierStart(c) || sigil) {
      int j = i + 1;
      while (j < n && (identifierPart(s.at(j)) || s.at(j) == QLatin1Char('.')))
        ++j;
      const QString word = s.mid(i, j - i);
      int k = j;
      while (k < n && s.at(k) == QLatin1Char(' '))
        ++k;
      const bool call = k < n && s.at(k) == QLatin1Char('(');
      int role = Variable;
      if (source) {
        const auto &words = vocabularyOf(dialect);
        if (words.control.contains(word))
          role = Control;
        else if (words.types.contains(word) || widthType(dialect, word) ||
                 ((dialect == Dialect::C || dialect == Dialect::Cpp) &&
                  word.endsWith(QStringLiteral("_t"))))
          role = Type;
        else if (words.keywords.contains(word))
          role = Keyword;
        else if (call)
          role = Function;
        else if (word.size() > 1 && word == word.toUpper() &&
                 word.at(0).isLetter())
          role = Constant;
      } else if (dialect == Dialect::LLVM) {
        if (c == QLatin1Char('@'))
          role = Function;
        else if (c == QLatin1Char('%'))
          role = Variable;
        else if (llvmWords().contains(word))
          role = Keyword;
        else if (word.size() > 1 && word.at(0) == QLatin1Char('i') &&
                 word.mid(1).toInt() > 0)
          role = Type;
        else
          role = Default;
      } else {
        // Textual IR: OPCODES in capitals, labels end with a colon.
        if (word == word.toUpper() && word.size() > 1)
          role = Keyword;
        else if (k < n && s.at(k) == QLatin1Char(':'))
          role = Function;
        else
          role = Variable;
      }
      add(i, j, role);
      i = j;
      continue;
    }
    if (!c.isSpace())
      add(i, i + 1, Punctuation);
    ++i;
  }
}

int CodeText::textLeft() const {
  return ::neverd::limits::gui_config::kCodeViewMargin +
         int((gutterChars_ + 2) * charWidth_) - horizontalScrollBar()->value();
}

QRect CodeText::cursorViewportRect() const {
  qreal x = textLeft();
  if (cursorLine_ >= 0 && cursorLine_ < lines_.size()) {
    auto &theme = Theme::instance();
    auto &layout = lines_[cursorLine_].styled.layout(
        theme.codeFont(), styleStamp_,
        [&theme](int role) { return theme.listingRole(role); });
    if (layout.lineCount())
      x += layout.lineAt(0).cursorToX(cursorColumn_);
  }
  return QRect(qRound(x),
               (cursorLine_ - verticalScrollBar()->value()) * lineHeight_, 1,
               lineHeight_);
}

int CodeText::lineAt(int y) const {
  return verticalScrollBar()->value() + y / std::max(1, lineHeight_);
}

int CodeText::columnAt(int line, int x) const {
  if (line < 0 || line >= lines_.size())
    return 0;
  auto &layout = lines_[line].styled.layout(Theme::instance().codeFont(),
                                            styleStamp_, codeColor);
  return layout.lineCount() ? layout.lineAt(0).xToCursor(x - textLeft()) : 0;
}

struct CodeText::RowsContext {
  /// The line the first row shows.
  int first = 0;
  bool selected = false, focus = false;
  std::pair<int, int> selectionFirst, selectionLast;
  TokenDots dots = TokenDots::Join;
  std::optional<BracketPair> brackets;
};

CodeText::RowFrame CodeText::rowFrame() const {
  return {viewport()->width(), viewport()->height(), lineHeight_, textLeft(),
          gutterChars_,        charWidth_,           styleStamp_};
}

CodeText::RowsContext CodeText::rowsContext() const {
  RowsContext context;
  context.first = verticalScrollBar()->value();
  const auto cursor = std::pair{cursorLine_, cursorColumn_};
  context.selectionFirst = anchor_ ? std::min(*anchor_, cursor) : cursor;
  context.selectionLast = anchor_ ? std::max(*anchor_, cursor) : cursor;
  context.selected = anchor_ && context.selectionFirst != context.selectionLast;
  context.focus = hasFocus();
  context.dots = tokenDots();
  context.brackets = bracketPair();
  return context;
}

CodeText::Row CodeText::rowAt(int index, const RowsContext &context) const {
  Row row;
  if (index < 0 || index >= lines_.size())
    return row;
  const Line &line = lines_[index];
  row.number = line.sourceLine + firstDisplayedLine_;
  row.text = line.styled.text;
  row.spans = line.styled.spans;
  row.current = index == cursorLine_;
  if (!row.current) {
    if (marked_.contains(index))
      row.tint = ColorRole::CodeLinkedLine;
    else if (line.folded)
      row.tint = ColorRole::CodeFold;
  }
  row.block = !line.block.isEmpty();
  row.blockFolded = row.block && line.blockFolded;
  if (!SearchHighlight.Text.isEmpty()) {
    for (const int at : SearchHighlight.matches(line.styled.text))
      row.fills.append({at, at + int(SearchHighlight.Text.size()),
                        ColorRole::ListingHighlight});
  } else {
    // Locked words keep their colors under the cursor's highlight.
    const auto mark = [&](const QString &word, ColorRole role) {
      for (const auto &[first, last] :
           highlightRanges(line.styled, word, std::nullopt, context.dots))
        row.fills.append({first, last, role});
    };
    const auto &locks = session_.highlightLocks();
    for (int slot = 0; slot < HighlightLocks::Colors; ++slot)
      if (const QString word = locks.word(slot); !word.isEmpty())
        mark(word, highlightLockRole(slot));
    if (!highlight_.isEmpty())
      mark(highlight_, ColorRole::ListingHighlight);
  }
  // The bracket under the cursor and its partner stand boxed.
  if (context.brackets)
    for (const auto &[at, column] :
         {std::pair{context.brackets->line, context.brackets->column},
          std::pair{context.brackets->partnerLine,
                    context.brackets->partnerColumn}})
      if (at == index)
        row.brackets.append(column);
  if (context.selected && index >= context.selectionFirst.first &&
      index <= context.selectionLast.first) {
    row.selectionStart = index == context.selectionFirst.first
                             ? context.selectionFirst.second
                             : 0;
    const int end = index == context.selectionLast.first
                        ? context.selectionLast.second
                        : int(line.styled.text.size());
    row.selectionLength = std::max(0, end - row.selectionStart);
  }
  if (row.current && context.focus)
    row.caret = cursorColumn_;
  return row;
}

void CodeText::paintRow(QPainter &painter, const RowFrame &frame,
                        const Row &line, int y, QTextLayout &layout) {
  const auto &theme = Theme::instance();
  const QRect row(0, y, frame.width, frame.lineHeight);
  if (line.current) {
    painter.fillRect(row, theme.color(ColorRole::ListingCurrentLine));
    // A high contrast theme outlines the line instead.
    paintDeviceBox(
        painter, row,
        DeviceBox{QColor(), theme.color(ColorRole::ListingCurrentLineBorder)});
  } else if (line.tint)
    painter.fillRect(row, theme.color(*line.tint));
  const int gutterRight = ::neverd::limits::gui_config::kCodeViewMargin +
                          int((frame.gutterChars + 2) * frame.charWidth);
  painter.save();
  // Within what is being painted: where no clip was set this is the text's
  // own area, as it was.
  painter.setClipRect(QRect(gutterRight, y,
                            std::max(0, frame.width - gutterRight),
                            frame.lineHeight),
                      Qt::IntersectClip);
  if (layout.lineCount()) {
    const QTextLine textLine = layout.lineAt(0);
    for (const RowFill &fill : line.fills) {
      const qreal x0 = textLine.cursorToX(fill.first);
      const qreal x1 = textLine.cursorToX(fill.last);
      paintHighlight(painter,
                     QRectF(frame.left + x0, y, x1 - x0, frame.lineHeight),
                     fill.role);
    }
    for (const int column : line.brackets) {
      const QRectF box(frame.left + textLine.cursorToX(column), y,
                       textLine.cursorToX(column + 1) -
                           textLine.cursorToX(column),
                       frame.lineHeight);
      painter.fillRect(box, theme.color(ColorRole::CodeBracketMatch));
      painter.setPen(theme.color(ColorRole::CodeBracketMatchBorder));
      painter.drawRect(box.adjusted(0.5, 0.5, -0.5, -0.5));
    }
  }
  QList<QTextLayout::FormatRange> selection;
  if (line.selectionLength >= 0) {
    QTextLayout::FormatRange range;
    range.start = line.selectionStart;
    range.length = line.selectionLength;
    range.format.setBackground(theme.color(ColorRole::ListingSelection));
    // A high contrast theme's selection takes a text color of its own.
    if (const QColor text = theme.color(ColorRole::ListingSelectionText);
        text.alpha() > 0)
      range.format.setForeground(text);
    selection.append(range);
  }
  layout.draw(&painter, QPointF(frame.left, y), selection);
  if (line.caret >= 0 && layout.lineCount()) {
    const qreal x = frame.left + layout.lineAt(0).cursorToX(line.caret);
    painter.fillRect(QRectF(x, y + 1, 2, frame.lineHeight - 2),
                     theme.color(ColorRole::ListingCursor));
  }
  painter.restore();
  painter.setPen(theme.color(ColorRole::CodeLineNumber));
  painter.drawText(
      QRect(::neverd::limits::gui_config::kCodeViewMargin, y,
            int(frame.gutterChars * frame.charWidth), frame.lineHeight),
      Qt::AlignRight | Qt::AlignVCenter, QString::number(line.number));
  if (line.block) {
    const qreal x = ::neverd::limits::gui_config::kCodeViewMargin +
                    (frame.gutterChars + 1.25) * frame.charWidth;
    const qreal middle = y + frame.lineHeight / 2.0;
    const qreal radius =
        std::min(frame.charWidth * 0.35, frame.lineHeight * 0.22);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const auto ink = line.blockFolded ? ColorRole::CodeFoldMarker
                                      : ColorRole::CodeLineNumber;
    painter.setPen(QPen(theme.color(ink), 1.3));
    if (line.blockFolded)
      painter.drawPolyline(QPolygonF{{x - radius / 2, middle - radius},
                                     {x + radius / 2, middle},
                                     {x - radius / 2, middle + radius}});
    else
      painter.drawPolyline(QPolygonF{{x - radius, middle - radius / 2},
                                     {x, middle + radius / 2},
                                     {x + radius, middle - radius / 2}});
    painter.restore();
  }
}

void CodeText::paintRows(QPainter &painter, const QRegion &region, bool told,
                         QVector<Row> *painted) const {
  const auto &theme = Theme::instance();
  const QRect area = viewport()->rect();
  painter.fillRect(area, theme.color(ColorRole::CodeBackground));
  if (lines_.isEmpty())
    return;
  const QFont font = theme.codeFont();
  painter.setFont(font);
  const RowFrame frame = rowFrame();
  const RowsContext context = rowsContext();
  const int last =
      std::min(int(lines_.size()) - 1, context.first + visibleLines());
  for (int i = context.first; i <= last; ++i) {
    const int at = i - context.first;
    const int y = at * lineHeight_;
    // A row keeps to itself at any scale: the edges of what it fills, of
    // what clips its text and of what a paint event may paint round alike.
    if (!region.intersects(QRect(0, y, area.width(), lineHeight_)))
      continue;
    QTextLayout &layout = lines_[i].styled.layout(font, styleStamp_, codeColor);
    if (told && at < knownRows_.size() && knownRows_[at].number > 0) {
      paintRow(painter, frame, knownRows_[at], y, layout);
    } else if (painted && at < painted->size()) {
      Row &row = (*painted)[at];
      row = rowAt(i, context);
      paintRow(painter, frame, row, y, layout);
    } else {
      paintRow(painter, frame, rowAt(i, context), y, layout);
    }
  }
}

void CodeText::paintEvent(QPaintEvent *event) {
  QPainter painter(viewport());
  // What showChanges has just told the viewport its rows show is what there
  // is to paint, while no one has said a change since: its rows are painted
  // from that.  Any other paint looks at the view itself, and for a change
  // no one spoke of, which is painted next.
  const bool told = std::exchange(rowsTold_, false) && !viewChanged_ &&
                    rowFrame() == knownFrame_;
  if (told) {
    paintRows(painter, event->region(), true);
  } else {
    QVector<Row> painted(knownRows_.size());
    for (Row &row : painted)
      row.number = UnknownRow;
    paintRows(painter, event->region(), false, &painted);
    if (!viewChanged_ && !rowsKnown(painted))
      updateView();
  }
  if (PaintCheck::enabled())
    PaintCheck::painted(
        *viewport(), painter, event->region(), !viewChanged_, paintChecked_,
        [this, told](QPainter &again, const QRegion &region, bool afresh) {
          paintRows(again, region, told && !afresh);
        });
}

void CodeText::updateView() {
  rowsTold_ = false;
  if (std::exchange(viewChanged_, true))
    return;
  QMetaObject::invokeMethod(this, &CodeText::showChanges, Qt::QueuedConnection);
}

bool CodeText::rowsKnown(const QVector<Row> &painted) const {
  const RowFrame frame = rowFrame();
  if (!(frame == knownFrame_))
    return false;
  const RowsContext context = rowsContext();
  for (qsizetype at = 0; at < knownRows_.size(); ++at) {
    const bool seen = at < painted.size() && painted[at].number != UnknownRow;
    if (!((seen ? painted[at] : rowAt(context.first + int(at), context)) ==
          knownRows_[at]))
      return false;
  }
  return true;
}

void CodeText::showChanges() {
  if (!std::exchange(viewChanged_, false))
    return;
  const RowFrame frame = rowFrame();
  const int rows =
      frame.lineHeight > 0
          ? (frame.height + frame.lineHeight - 1) / frame.lineHeight
          : 0;
  // Another frame moves or resizes every row.
  const bool all = !(frame == knownFrame_) || knownRows_.size() != rows;
  knownFrame_ = frame;
  knownRows_.resize(rows);
  const RowsContext context = rowsContext();
  // The rows that changed, as the runs of them that lie one under another.
  QRegion changed;
  int run = -1;
  const auto close = [&](int end) {
    if (run >= 0)
      changed += QRect(0, run * frame.lineHeight, frame.width,
                       (end - run) * frame.lineHeight);
    run = -1;
  };
  for (int at = 0; at < rows; ++at) {
    Row row = rowAt(context.first + at, context);
    if (!all && row == knownRows_[at]) {
      close(at);
      continue;
    }
    knownRows_[at] = std::move(row);
    if (run < 0)
      run = at;
  }
  close(rows);
  if (all) {
    viewport()->update();
    rowsUpdated_ = viewport()->rect();
    pixelsAsked_ +=
        quint64(viewport()->width()) * quint64(viewport()->height());
  } else if (!changed.isEmpty()) {
    viewport()->update(changed);
    rowsUpdated_ += changed;
    for (const QRect &rect : changed)
      pixelsAsked_ += quint64(rect.width()) * quint64(rect.height());
  }
  rowsTold_ = all || !changed.isEmpty();
}

void CodeText::moveCursor(int line, int column, bool extend) {
  selectAllAfterLoad_ = false;
  pendingAddress_.reset();
  selectedAddress_.reset();
  if (lines_.isEmpty())
    return;
  if (extend && !anchor_)
    anchor_ = std::pair{cursorLine_, cursorColumn_};
  else if (!extend)
    anchor_.reset();
  cursorLine_ = std::clamp(line, 0, int(lines_.size()) - 1);
  cursorColumn_ =
      std::clamp(column, 0, int(lines_[cursorLine_].styled.text.size()));
  auto *bar = verticalScrollBar();
  if (cursorLine_ < bar->value())
    bar->setValue(cursorLine_);
  else if (cursorLine_ >= bar->value() + visibleLines())
    bar->setValue(cursorLine_ - visibleLines() + 1);
  // A move of the code's own leaves the rows the disassembly marked, and
  // takes the disassembly along.
  if (!following_) {
    marked_.clear();
    if (const auto address = currentAddress())
      emit locationChanged(*address);
  }
  updateView();
  emit cursorChanged();
}

std::optional<Address> CodeText::currentAddress() const {
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size())
    return std::nullopt;
  if (lines_[cursorLine_].addresses.isEmpty()) {
    // A definition navigates to the instruction without becoming a second
    // instruction mapping that would intercept disassembly selections.
    const int line = lines_[cursorLine_].sourceLine;
    if (auto link = assemblyLinks_.constFind(line);
        link != assemblyLinks_.cend() &&
        assemblyDefinitions_.value(link->target, -1) == line)
      return link->target;
    return std::nullopt;
  }
  if (selectedAddress_ &&
      lines_[cursorLine_].addresses.contains(*selectedAddress_))
    return selectedAddress_;
  return lines_[cursorLine_].addresses.front();
}

QVector<Address> CodeText::currentAddresses() const {
  return cursorLine_ >= 0 && cursorLine_ < lines_.size()
             ? lines_[cursorLine_].addresses
             : QVector<Address>{};
}

void CodeText::selectAddress(Address address) {
  if (loading_) {
    pendingAddress_ = address;
    return;
  }
  // Unfold the mapped original row, rather than selecting a summary whose
  // instruction addresses belong to several hidden source rows.
  for (const auto &value : sourceRows_) {
    const auto row = value.toMap();
    const auto addresses = row.value(QStringLiteral("addresses")).toList();
    if (std::none_of(addresses.cbegin(), addresses.cend(),
                     [address](const QVariant &value) {
                       return parseAddress(value.toString()) == address;
                     }))
      continue;
    const int sourceLine = row.value(QStringLiteral("line"), -1).toInt();
    if (library_.unfoldSourceLine(sourceLine)) {
      rebuildLines();
      emit foldingChanged();
    }
    break;
  }
  QVector<int> rows;
  for (int i = 0; i < lines_.size(); ++i)
    if (lines_[i].addresses.contains(address))
      rows.append(i);
  if (!rows.isEmpty()) {
    // The disassembly stays on the instruction the user selected there,
    // though the row's first mapping may be another one.
    const QScopedValueRollback<bool> following(following_, true);
    moveCursor(rows.front(), 0, false);
    // Preserve an assembly address that is one of several on this row, so
    // a Tab round trip returns to the instruction the user selected.
    selectedAddress_ = address;
  }
  marked_ = rows;
  updateView();
  emit addressSelected(address, !marked_.isEmpty());
}

void CodeText::revealAddress(Address address) {
  if (loading_ || lines_.isEmpty())
    return;
  QVector<int> rows;
  for (int i = 0; i < lines_.size(); ++i)
    if (lines_[i].addresses.contains(address))
      rows.append(i);
  // A row already under the cursor keeps it where the user put it.
  if (!rows.isEmpty() && !rows.contains(cursorLine_)) {
    const QScopedValueRollback<bool> following(following_, true);
    moveCursor(rows.front(), 0, false);
  }
  if (!rows.isEmpty())
    selectedAddress_ = address;
  marked_ = rows;
  updateView();
}

CodeText::SourcePlace CodeText::currentPlace() const {
  const int line = lines_[cursorLine_].sourceLine;
  return {line, library_.originalColumn(line, cursorColumn_),
          lines_[std::clamp(verticalScrollBar()->value(), 0,
                            int(lines_.size()) - 1)]
              .sourceLine};
}

int CodeText::shownLine(int sourceLine) const {
  // Folding keeps the source order, so the shown lines' source lines rise.
  const auto shown = std::partition_point(
      lines_.cbegin(), lines_.cend(),
      [sourceLine](const Line &line) { return line.sourceLine < sourceLine; });
  return shown == lines_.cend() ? int(lines_.size()) - 1
                                : int(shown - lines_.cbegin());
}

void CodeText::keepPlace(Address address) {
  // An explicit address jump supersedes this document's local stops.
  clearHelperHistory();
  if (!function_ || loading_ || interrupted_ || cursorLine_ >= lines_.size())
    return;
  keptPlaces_.removeIf(
      [address](const KeptPlace &kept) { return kept.address == address; });
  if (keptPlaces_.size() >=
      qsizetype(::neverd::limits::gui::kDisassemblyViewMaxHistory))
    keptPlaces_.removeFirst();
  keptPlaces_.append(
      {address, *function_, representation_, sourceOptions_, currentPlace()});
}

const CodeText::KeptPlace *CodeText::keptPlace(Address address) const {
  const auto kept = std::find_if(
      keptPlaces_.cbegin(), keptPlaces_.cend(),
      [address](const KeptPlace &kept) { return kept.address == address; });
  // Another representation or option set lays out other lines.
  if (kept == keptPlaces_.cend() || kept->representation != representation_ ||
      kept->options != sourceOptions_)
    return nullptr;
  return &*kept;
}

std::optional<int> CodeText::keptLine(Address address, Address function) const {
  if (const KeptPlace *kept = keptPlace(address);
      kept && kept->function == function)
    return kept->place.cursorLine + 1;
  return std::nullopt;
}

bool CodeText::returnToPlace(Address address) {
  const KeptPlace *kept = keptPlace(address);
  // Another function lays out other lines too.
  if (!kept || kept->function != function_ || interrupted_)
    return false;
  if (loading_) {
    placeAfterLoad_ = kept->place;
    return true;
  }
  if (lines_.isEmpty())
    return false;
  restorePlace(kept->place);
  if (lines_[cursorLine_].addresses.contains(address))
    selectedAddress_ = address;
  return true;
}

void CodeText::restorePlace(SourcePlace place) {
  const QScopedValueRollback<bool> following(following_, true);
  moveCursor(shownLine(place.cursorLine),
             library_.projectedColumn(place.cursorLine, place.cursorColumn),
             false);
  verticalScrollBar()->setValue(shownLine(place.topLine));
}

CodeText::HelperPlace CodeText::currentHelperPlace() const {
  return {currentPlace(), horizontalScrollBar()->value(), preludeFolded()};
}

void CodeText::clearHelperHistory() {
  helperBack_.clear();
  helperForward_.clear();
}

bool CodeText::navigateHelper(bool forward) {
  auto &from = forward ? helperForward_ : helperBack_;
  if (from.isEmpty())
    return false;
  // Capture the view before changing the fold, in either direction.
  auto &to = forward ? helperBack_ : helperForward_;
  to.append(currentHelperPlace());
  const auto target = from.takeLast();
  setRegionFolded(QLatin1String(PreludeRegion), target.folded);
  restorePlace(target.source);
  horizontalScrollBar()->setValue(target.horizontal);
  highlight_ = currentToken();
  updateView();
  return true;
}

QString CodeText::currentToken() const {
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size())
    return {};
  return lines_[cursorLine_].styled.tokenAt(cursorColumn_, tokenDots());
}

QString CodeText::cursorLineText() const {
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size())
    return {};
  return lines_[cursorLine_].styled.text;
}

QJsonObject CodeText::targetOf(const EditName &name) {
  QJsonObject target = name.target;
  target["name"] = name.name;
  return target;
}

std::optional<QJsonObject> CodeText::renameTarget() const {
  if (!function_ || loading_ || interrupted_)
    return std::nullopt;
  const auto display = displayPosition(cursorLine_, cursorColumn_);
  if (!library_.regionAt(display).isEmpty() ||
      !library_.assemblySource(display).isEmpty())
    return std::nullopt;
  const auto position =
      library_.hasProjection() ? library_.originalPosition(display) : display;
  for (const auto &name : editNames_)
    if (position >= name.begin && position < name.end)
      return targetOf(name);
  if (editMetadata_)
    return std::nullopt;
  const auto token = currentToken();
  if (const auto at = objectAddress(token))
    return QJsonObject{{"address", hexAddress(*at)}, {"name", token}};
  if (const auto name = sourceNameAt(cursorLine_, cursorColumn_)) {
    if (name->second.address)
      return QJsonObject{{"address", hexAddress(*name->second.address)},
                         {"name", token}};
    return QJsonObject{{"query", name->second.symbol}, {"name", token}};
  }
  if (const auto linked = linkedSymbol(token))
    return QJsonObject{{"query", *linked}, {"name", token}};
  // Fast pseudocode spells the image's functions and data by their names
  // and declares none of them: a word of it is resolved as a name, as a jump
  // to it is, and a word that names nothing of the image says so.
  if (representation_ == CodeView::fastRepresentation() && !token.isEmpty() &&
      (token.front().isLetter() || token.front() == QLatin1Char('_')))
    return QJsonObject{{"query", token}, {"name", token}};
  return std::nullopt;
}

namespace {
bool sameLocalTarget(const QJsonObject &a, const QJsonObject &b) {
  return a.value("kind").toString() == QLatin1String("local") &&
         b.value("kind").toString() == QLatin1String("local") &&
         !b.value("original").toString().isEmpty() &&
         !b.value("identity").toString().isEmpty() &&
         a.value("original") == b.value("original") &&
         a.value("identity") == b.value("identity");
}
} // namespace

QVector<CodeText::LocalReference>
CodeText::localReferences(const QJsonObject &target) const {
  QVector<LocalReference> references;
  if (!function_ || loading_ || interrupted_ ||
      !sameLocalTarget(target, target))
    return references;
  QVector<int> starts{0};
  for (int i = 0; i + 1 < source_.size(); ++i)
    if (source_.at(i) == QLatin1Char('\n'))
      starts.append(i + 1);
  for (const auto &name : editNames_) {
    if (!sameLocalTarget(name.target, target))
      continue;
    const int line =
        int(std::upper_bound(starts.cbegin(), starts.cend(), name.begin) -
            starts.cbegin()) -
        1;
    const int end =
        line + 1 < starts.size() ? starts[line + 1] - 1 : int(source_.size());
    references.append({line, name.begin - starts[line], name.begin, name.end,
                       source_.mid(starts[line], end - starts[line])});
  }
  std::sort(references.begin(), references.end(),
            [](const LocalReference &a, const LocalReference &b) {
              return a.begin < b.begin;
            });
  return references;
}

bool CodeText::selectLocalReference(const QJsonObject &target,
                                    const LocalReference &reference) {
  if (!function_ || loading_ ||
      std::none_of(
          editNames_.cbegin(), editNames_.cend(), [&](const EditName &name) {
            return name.begin == reference.begin && name.end == reference.end &&
                   sameLocalTarget(name.target, target);
          }))
    return false;
  if (library_.unfoldSourceLine(reference.line)) {
    rebuildLines();
    emit foldingChanged();
  }
  const int line = library_.hasProjection()
                       ? library_.displayLine(reference.line)
                       : reference.line;
  if (line < 0 || line >= lines_.size())
    return false;
  const int column = library_.projectedColumn(reference.line, reference.column);
  const int endColumn = column + reference.end - reference.begin;
  marked_.clear();
  highlight_ = source_.mid(reference.begin, reference.end - reference.begin);
  // Leave the cursor inside the name so X/N can act on it again. The anchor
  // at its end still selects exactly the referenced identifier for copying.
  moveCursor(line, endColumn, false);
  moveCursor(line, column, true);
  auto &layout = lines_[line].styled.layout(Theme::instance().codeFont(),
                                            styleStamp_, codeColor);
  if (layout.lineCount()) {
    const qreal left = textLeft() + layout.lineAt(0).cursorToX(column);
    const qreal right = textLeft() + layout.lineAt(0).cursorToX(endColumn);
    const qreal margin = textLeft() + horizontalScrollBar()->value();
    auto *across = horizontalScrollBar();
    if (left < margin)
      across->setValue(across->value() - int(std::ceil(margin - left)));
    else if (right > viewport()->width())
      across->setValue(across->value() +
                       int(std::ceil(right - viewport()->width())));
  }
  updateView();
  return true;
}

std::optional<QJsonObject> CodeText::commentTarget() const {
  if (!function_ || loading_ || interrupted_ || lines_.isEmpty())
    return std::nullopt;
  const auto position = displayPosition(cursorLine_, 0);
  if (library_.regionAt(position) == QLatin1String(PreludeRegion))
    return QJsonObject{{"mapped_address", hexAddress(*function_)}};
  if (!library_.regionAt(position).isEmpty())
    return std::nullopt;
  const int line =
      library_.hasProjection() ? library_.sourceLineAt(position) : cursorLine_;
  for (const auto &value : sourceRows_) {
    const auto row = value.toMap();
    if (row.value("line").toInt() != line || !row.contains("code_anchor"))
      continue;
    QJsonObject target{{"line", line},
                       {"anchor", row.value("code_anchor").toString()},
                       {"text", row.value("code_comment").toString()}};
    // A note saved before the engine could map this row retains its source
    // identity; adding an address mapping must not hide subsequent edits. A
    // label's row maps to its block only for navigation: the worker shows an
    // instruction's comment on the rows the engine maps, so a note on the
    // label stays the line's.
    if (!row.value("code_comment_is_source").toBool() &&
        !lines_[cursorLine_].label)
      if (const auto at = currentAddress())
        target["mapped_address"] = hexAddress(*at);
    return target;
  }
  return std::nullopt;
}

std::optional<CodeText::NumberTarget> CodeText::numberTarget() const {
  // The worker edits the source views it decorates.
  if (!function_ || loading_ || interrupted_ || lines_.isEmpty() ||
      !editMetadata_ || !CodeView::isSource(representation_) ||
      cursorLine_ >= lines_.size())
    return std::nullopt;
  const auto display = displayPosition(cursorLine_, cursorColumn_);
  if (!library_.regionAt(display).isEmpty() ||
      !library_.assemblySource(display).isEmpty())
    return std::nullopt;
  const int position =
      library_.hasProjection() ? library_.originalPosition(display) : display;
  const int start =
      position > 0
          ? int(source_.lastIndexOf(QLatin1Char('\n'), position - 1)) + 1
          : 0;
  const int line = int(QStringView(source_).left(start).count(u'\n'));
  QVariantMap row;
  for (const auto &value : sourceRows_)
    if (auto candidate = value.toMap();
        candidate.value("line").toInt() == line &&
        candidate.contains("code_anchor")) {
      row = std::move(candidate);
      break;
    }
  if (row.isEmpty())
    return std::nullopt;
  NumberTarget target;
  target.line = line;
  target.anchor = row.value("code_anchor").toString();
  const QString language = this->language();
  target.syntax = language == QLatin1String("rust") ? LiteralSyntax::Rust
                  : language == QLatin1String("go") ? LiteralSyntax::Go
                                                    : LiteralSyntax::C;
  // A block comment carries over lines; the lines before say whether this
  // one starts in one.
  bool inComment = false;
  for (int at = 0; at < start;) {
    const int end = int(source_.indexOf(QLatin1Char('\n'), at));
    if (end < 0 || end >= start)
      break;
    (void)integerLiterals(source_.mid(at, end - at).toStdString(),
                          target.syntax, inComment);
    at = end + 1;
  }
  bool anchorInComment = inComment;
  int end = int(source_.indexOf(QLatin1Char('\n'), start));
  if (end < 0)
    end = int(source_.size());
  const auto shown = integerLiterals(
      source_.mid(start, end - start).toStdString(), target.syntax, inComment);
  // The engine's own spelling, which the worker spells the other bases from;
  // the shown line counts the same literals.
  const auto written = integerLiterals(target.anchor.toStdString(),
                                       target.syntax, anchorInComment);
  // The literal under the cursor, or the one it just passed.
  const auto column =
      std::size_t(source_.mid(start, position - start).toUtf8().size());
  for (std::size_t i = 0; i < shown.size() && i < written.size(); ++i) {
    if (column < shown[i].Begin || column > shown[i].End ||
        (column == shown[i].End && i + 1 < shown.size() &&
         shown[i + 1].Begin == column))
      continue;
    target.index = int(i);
    target.literal = written[i];
    target.shown = shown[i].Radix;
    const auto radix = row.value("code_number_radixes")
                           .toMap()
                           .value(QString::number(i))
                           .toString();
    target.chosen =
        literalRadixNamed(radix.toStdString()).value_or(LiteralRadix::Number);
    return target;
  }
  return std::nullopt;
}

QString CodeText::selectedText() const {
  if (lines_.isEmpty())
    return {};
  const auto cursor = std::pair{cursorLine_, cursorColumn_};
  const bool selected = anchor_ && *anchor_ != cursor;
  const auto first =
      selected ? std::min(*anchor_, cursor) : std::pair{cursorLine_, 0};
  const auto last =
      selected
          ? std::max(*anchor_, cursor)
          : std::pair{cursorLine_, int(lines_[cursorLine_].styled.text.size())};
  // A reading projection copies as the code it stands for.
  if (library_.anyFolded() || library_.compactStack()) {
    const int begin = displayPosition(first.first, first.second);
    const int end = displayPosition(last.first, last.second);
    return library_.originalSelection(begin, end);
  }
  QStringList text;
  for (int i = first.first; i <= last.first && i < lines_.size(); ++i) {
    const int begin = i == first.first ? first.second : 0;
    const int end =
        i == last.first ? last.second : int(lines_[i].styled.text.size());
    text.append(lines_[i].styled.text.mid(begin, end - begin));
  }
  return text.join(QLatin1Char('\n'));
}

QString CodeText::cursorWord() const {
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size() ||
      !library_.regionAt(displayPosition(cursorLine_, cursorColumn_)).isEmpty())
    return {};
  if (const auto name = sourceNameAt(cursorLine_, cursorColumn_))
    return name->first;
  return tokenAt(cursorLine_, cursorColumn_);
}

std::optional<CodeText::BracketPair> CodeText::bracketPair() const {
  const std::tuple at{cursorLine_, cursorColumn_, linesStamp_};
  if (at == bracketsAt_)
    return brackets_;
  bracketsAt_ = at;
  brackets_.reset();
  // A bracket of the code itself; one in a string, a comment or a folded
  // summary is text.
  const auto bracket = [this](int line, int column) {
    const auto *span = lines_[line].styled.spanAt(column);
    return span && span->role == Punctuation;
  };
  const QStringView Opening = u"([{", Closing = u")]}";
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size() ||
      cursorColumn_ >= lines_[cursorLine_].styled.text.size())
    return brackets_;
  // Hex-Rays pairs the bracket the cursor is on, not the one before it.
  const QChar on = lines_[cursorLine_].styled.text.at(cursorColumn_);
  const auto opening = Opening.indexOf(on), closing = Closing.indexOf(on);
  if ((opening < 0 && closing < 0) || !bracket(cursorLine_, cursorColumn_))
    return brackets_;
  const QChar partner =
      opening >= 0 ? Closing.at(opening) : Opening.at(closing);
  const int step = opening >= 0 ? 1 : -1;
  int depth = 0;
  for (int line = cursorLine_; line >= 0 && line < lines_.size();
       line += step) {
    const QString &text = lines_[line].styled.text;
    int column = line != cursorLine_ ? (step > 0 ? 0 : int(text.size()) - 1)
                                     : cursorColumn_;
    for (; column >= 0 && column < text.size(); column += step) {
      const QChar c = text.at(column);
      if ((c != on && c != partner) || !bracket(line, column))
        continue;
      if ((depth += c == on ? 1 : -1) == 0) {
        brackets_ = BracketPair{cursorLine_, cursorColumn_, line, column};
        return brackets_;
      }
    }
  }
  return brackets_;
}

QString CodeText::copyText() const {
  if (anchor_ && *anchor_ != std::pair{cursorLine_, cursorColumn_})
    return selectedText();
  // A folded summary copies the code it stands for.
  if (cursorLine_ >= 0 && cursorLine_ < lines_.size() &&
      !library_.regionAt(displayPosition(cursorLine_, cursorColumn_)).isEmpty())
    return selectedText();
  return cursorWord();
}

QString CodeText::allText() const {
  QString text = source_;
  if (text.endsWith(QLatin1Char('\n')))
    text.chop(1);
  return text;
}

bool CodeText::findText(const QString &text, bool forward) {
  if (text.isEmpty())
    return false;
  const bool folding = (!loading_ || refreshPages_) && library_.hasProjection();
  QVector<int> starts{0};
  for (int i = 0; i + 1 < source_.size(); ++i)
    if (source_[i] == '\n')
      starts.append(i + 1);
  // Search from the row after the cursor's. A summary standing for whole
  // rows, such as the prelude or a library operation, is the cursor's row;
  // the hidden body of a block follows its header.
  int current = cursorLine_;
  if (folding && cursorLine_ < lines_.size())
    current = library_.sourceLineAt(displayPosition(
        cursorLine_,
        forward ? int(lines_[cursorLine_].styled.text.size()) : 0));
  for (int step = 1; step <= starts.size(); ++step) {
    const int index = forward ? current + step : current - step;
    if (index < 0 || index >= starts.size())
      break;
    const int end =
        index + 1 < starts.size() ? starts[index + 1] : int(source_.size());
    const int column = int(source_.mid(starts[index], end - starts[index])
                               .indexOf(text, 0, Qt::CaseInsensitive));
    if (column >= 0) {
      const int begin = starts[index] + column;
      const bool revealed =
          folding && revealStackRange(begin, begin + int(text.size()));
      if (folding && (library_.unfoldSourceLine(index) || revealed)) {
        rebuildLines();
        emit foldingChanged();
      }
      const int position =
          folding ? library_.projectedPosition(starts[index] + column)
                  : starts[index] + column;
      const auto next =
          std::upper_bound(lineStarts_.cbegin(), lineStarts_.cend(), position);
      const int line = std::max(0, int(next - lineStarts_.cbegin()) - 1);
      if (line >= lineStarts_.size())
        return false;
      highlight_ = text;
      moveCursor(line, position - lineStarts_[line], false);
      return true;
    }
  }
  return false;
}

std::pair<int, int> CodeText::searchSelection() const {
  if (lines_.isEmpty())
    return {0, 0};
  const auto [cursor, selected] = sourcePoints();
  const int anchor = selected.value_or(cursor);
  return {std::min(cursor, anchor), std::max(cursor, anchor)};
}

QString CodeText::searchSeed() const {
  const auto [begin, end] = searchSelection();
  const auto selected = source_.mid(begin, end - begin);
  return !selected.isEmpty() && !selected.contains(u'\n') ? selected
                                                          : currentToken();
}

void CodeText::setSearchHighlight(const ViewSearchQuery &query) {
  SearchHighlight = query;
  updateView();
}

bool CodeText::selectSearchRange(int begin, int length) {
  if (!complete() || begin < 0 || length <= 0 || begin > source_.size() ||
      length > source_.size() - begin)
    return false;
  const int line = QStringView(source_).left(begin).count(u'\n');
  const int lastLine =
      line + QStringView(source_).mid(begin, length).count(u'\n');
  bool unfolded = revealStackRange(begin, begin + length);
  for (int row = line; row <= lastLine; ++row)
    unfolded |= library_.unfoldSourceLine(row);
  if (unfolded) {
    rebuildLines();
    emit foldingChanged();
  }
  const auto projected = [this](int at) {
    const int position =
        library_.hasProjection() ? library_.projectedPosition(at) : at;
    const int row =
        std::clamp(int(std::upper_bound(lineStarts_.cbegin(),
                                        lineStarts_.cend(), position) -
                       lineStarts_.cbegin()) -
                       1,
                   0, int(lines_.size()) - 1);
    return std::pair{row, position - lineStarts_[row]};
  };
  const auto first = projected(begin);
  const auto last = projected(begin + length);
  // Searching this pane must not navigate the assembly or request another
  // function. Tab remains the explicit synchronization gesture.
  const QScopedValueRollback<bool> following(following_, true);
  moveCursor(first.first, first.second, false);
  moveCursor(last.first, last.second, true);
  revealColumns(first.first, first.second, last.second);
  return true;
}

void CodeText::revealColumns(int line, int begin, int end) {
  auto &layout = lines_[line].styled.layout(Theme::instance().codeFont(),
                                            styleStamp_, codeColor);
  if (layout.lineCount()) {
    const qreal left = textLeft() + layout.lineAt(0).cursorToX(begin);
    const qreal right = textLeft() + layout.lineAt(0).cursorToX(end);
    const qreal gutter = textLeft() + horizontalScrollBar()->value();
    if (left < gutter || right - left > viewport()->width() - gutter)
      horizontalScrollBar()->setValue(horizontalScrollBar()->value() +
                                      int(left - gutter));
    else if (right > viewport()->width())
      horizontalScrollBar()->setValue(horizontalScrollBar()->value() +
                                      int(right - viewport()->width()));
  }
}

void CodeText::keyPressEvent(QKeyEvent *event) {
  const bool shift = event->modifiers() & Qt::ShiftModifier;
  // The highlight follows the cursor, as IDA's does, so Copy takes the word
  // it marks.
  const auto move = [&](int line, int column) {
    moveCursor(line, column, shift);
    highlight_ = cursorWord();
  };
  switch (event->key()) {
  case Qt::Key_Up:
    move(cursorLine_ - 1, cursorColumn_);
    return;
  case Qt::Key_Down:
    move(cursorLine_ + 1, cursorColumn_);
    return;
  case Qt::Key_PageUp:
    move(cursorLine_ - visibleLines() + 1, cursorColumn_);
    return;
  case Qt::Key_PageDown:
    move(cursorLine_ + visibleLines() - 1, cursorColumn_);
    return;
  case Qt::Key_Left:
    move(cursorLine_, cursorColumn_ - 1);
    return;
  case Qt::Key_Right:
    move(cursorLine_, cursorColumn_ + 1);
    return;
  case Qt::Key_Home:
    move((event->modifiers() & Qt::ControlModifier) ? 0 : cursorLine_, 0);
    return;
  case Qt::Key_End:
    if ((event->modifiers() & Qt::ControlModifier) && !lines_.isEmpty())
      move(int(lines_.size()) - 1, int(lines_.back().styled.text.size()));
    else if (cursorLine_ < lines_.size())
      move(cursorLine_, int(lines_[cursorLine_].styled.text.size()));
    return;
  default:
    break;
  }
  if (event->matches(QKeySequence::Copy)) {
    // Blank space leaves the clipboard as it was, as in IDA.
    if (const QString text = copyText(); !text.isEmpty())
      QApplication::clipboard()->setText(text);
    return;
  }
  if (event->matches(QKeySequence::SelectAll)) {
    selectAll();
    return;
  }
  const auto foldModifiers = Qt::ControlModifier | Qt::ShiftModifier;
  if ((event->modifiers() & foldModifiers) == foldModifiers) {
    if (event->key() == Qt::Key_BracketLeft ||
        event->key() == Qt::Key_BraceLeft) {
      setCurrentBlockFolded(true);
      return;
    }
    if (event->key() == Qt::Key_BracketRight ||
        event->key() == Qt::Key_BraceRight) {
      setCurrentBlockFolded(false);
      return;
    }
  }
  // Keypad +/- also fold source blocks, while retaining the prelude gestures.
  if (event->modifiers() & Qt::KeypadModifier) {
    if (event->key() == Qt::Key_Plus) {
      if (const QString id =
              library_.regionAt(displayPosition(cursorLine_, cursorColumn_));
          !id.isEmpty()) {
        setRegionFolded(id, false);
      } else
        setCurrentBlockFolded(false);
      return;
    }
    if (event->key() == Qt::Key_Minus) {
      if (setCurrentBlockFolded(true))
        return;
      if (hasPrelude() && !preludeFolded() &&
          cursorLine_ < prelude_.value("lines").toInteger(0))
        setPreludeFolded(true);
      else if (hasEpilogue() && !epilogueFolded() && cursorLine_ >= 0 &&
               cursorLine_ < lines_.size() &&
               lines_[cursorLine_].sourceLine >= epilogueLine())
        setEpilogueFolded(true);
      return;
    }
  }
  QAbstractScrollArea::keyPressEvent(event);
}

void CodeText::selectAll() {
  selectAllAfterLoad_ = loading_;
  if (lines_.isEmpty())
    return;
  pendingAddress_.reset();
  selectedAddress_.reset();
  anchor_ = std::pair{0, 0};
  cursorLine_ = int(lines_.size()) - 1;
  cursorColumn_ = int(lines_.back().styled.text.size());
  updateView();
}

void CodeText::dragTo(const QPoint &position) {
  if (lines_.isEmpty())
    return;
  selectAllAfterLoad_ = false;
  pendingAddress_.reset();
  selectedAddress_.reset();
  const QRect area = viewport()->rect();
  const int y = std::clamp(position.y(), 0, std::max(0, area.height() - 1));
  const int line = std::clamp(lineAt(y), 0, int(lines_.size()) - 1);
  if (!anchor_)
    anchor_ = std::pair{cursorLine_, cursorColumn_};
  cursorLine_ = line;
  cursorColumn_ = columnAt(line, position.x());
  updateView();
}

void CodeText::mousePressEvent(QMouseEvent *event) {
  setFocus(Qt::MouseFocusReason);
  selecting_ = false;
  dragScroll_.stop();
  if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)
    return;
  if (event->button() == Qt::LeftButton) {
    if (const QString id = blockAt(event->position().toPoint());
        !id.isEmpty()) {
      setRegionFolded(id, !library_.isFolded(id));
      return;
    } else if (const QString id = regionAt(event->position().toPoint());
               !id.isEmpty()) {
      setRegionFolded(id, false);
      return;
    }
  }
  const int line =
      std::min(lineAt(int(event->position().y())), int(lines_.size()) - 1);
  if (line < 0)
    return;
  const int column = columnAt(line, int(event->position().x()));
  // A right click inside the selection keeps it for the menu's Copy.
  if (event->button() == Qt::RightButton && anchor_) {
    const auto at = std::pair{line, column};
    const auto cursor = std::pair{cursorLine_, cursorColumn_};
    if (std::min(*anchor_, cursor) <= at && at <= std::max(*anchor_, cursor))
      return;
  }
  moveCursor(line, column, event->modifiers() & Qt::ShiftModifier);
  // Either button marks the word Copy then takes, the menu's too.
  highlight_ = cursorWord();
  if (event->button() == Qt::LeftButton) {
    selecting_ = true;
    dragPoint_ = event->position().toPoint();
  }
  updateMouseCursor(event->position().toPoint());
  updateView();
}

void CodeText::mouseMoveEvent(QMouseEvent *event) {
  updateMouseCursor(event->position().toPoint());
  if (!hintRect_.contains(event->position().toPoint())) {
    ++hintSerial_;
    hintRect_ = {};
  }
  if (!selecting_ || !(event->buttons() & Qt::LeftButton) || lines_.isEmpty())
    return;
  dragPoint_ = event->position().toPoint();
  dragTo(dragPoint_);
  if (viewport()->rect().contains(dragPoint_))
    dragScroll_.stop();
  else if (!dragScroll_.isActive())
    dragScroll_.start();
}

void CodeText::mouseReleaseEvent(QMouseEvent *event) {
  selecting_ = false;
  dragScroll_.stop();
  updateMouseCursor(event->position().toPoint());
  if (anchor_ && *anchor_ == std::pair{cursorLine_, cursorColumn_})
    anchor_.reset();
}

void CodeText::mouseDoubleClickEvent(QMouseEvent *event) {
  if (event->button() != Qt::LeftButton ||
      !blockAt(event->position().toPoint()).isEmpty())
    return;
  // The emitter's exact target also works for C projections, debug-only
  // names and linker veneers that cannot be resolved by their printed name.
  if (const auto name = sourceNameAt(cursorLine_, cursorColumn_)) {
    emit nameActivated(name->second.address ? hexAddress(*name->second.address)
                       : name->second.symbol.isEmpty() ? name->second.identifier
                                                       : name->second.symbol);
    return;
  }
  if (dialectOf(representation_, pageLanguage_) == Dialect::LLVM) {
    activateLLVMToken();
    return;
  }
  const QString token = currentToken();
  // A goto label is a place in this function: the code goes to the label,
  // the disassembly to the block it labels.
  if (activateLabel(token))
    return;
  // So is the function's frame: the disassembly goes to where the function
  // begins, or to where it reads or writes the member, while the code stays.
  if (const auto frame = frameAddress(token)) {
    emit labelActivated(*frame);
    return;
  }
  // A type, macro or inline helper opens at its declaration; the
  // language's own words name nothing in the binary.
  const auto &words = vocabularyOf(dialectOf(representation_, pageLanguage_));
  if (token.isEmpty() || goToDeclaration(token) ||
      words.control.contains(token) || words.keywords.contains(token) ||
      words.types.contains(token))
    return;
  // A global shows at its address, whatever C called it there.
  if (const auto address = objectAddress(token)) {
    emit objectActivated(*address);
    return;
  }
  // A C++ function links by its mangled symbol, which the binary names.
  emit nameActivated(linkedSymbol(token).value_or(token));
}

bool CodeText::hasPrelude() const {
  return library_.hasRegion(QLatin1String(PreludeRegion));
}

bool CodeText::preludeFolded() const {
  return library_.isFolded(QLatin1String(PreludeRegion));
}

void CodeText::setPreludeFolded(bool folded) {
  if (!hasPrelude() || preludeFolded() == folded)
    return;
  library_.setRegionFolded(QLatin1String(PreludeRegion), folded);
  rebuildLines();
  if (folded)
    moveCursor(0, 0, false);
  emit foldingChanged();
}

bool CodeText::hasEpilogue() const {
  return library_.hasRegion(QLatin1String(EpilogueRegion));
}

bool CodeText::epilogueFolded() const {
  return library_.isFolded(QLatin1String(EpilogueRegion));
}

void CodeText::setEpilogueFolded(bool folded) {
  if (!hasEpilogue() || epilogueFolded() == folded)
    return;
  library_.setRegionFolded(QLatin1String(EpilogueRegion), folded);
  rebuildLines();
  if (folded && cursorLine_ >= lines_.size())
    moveCursor(int(lines_.size()) - 1, 0, false);
  emit foldingChanged();
}

int CodeText::epilogueLine() const {
  return int(source_.count(QLatin1Char('\n')) -
             epilogue_.value("lines").toInteger(0));
}

QString CodeText::tokenAt(int line, int column) const {
  if (line < 0 || line >= lines_.size())
    return {};
  if (dialectOf(representation_, pageLanguage_) != Dialect::LLVM)
    return lines_[line].styled.tokenAt(column, tokenDots());
  const auto token = llvmTokenAt(lines_[line].styled.text, column);
  return token ? token->text : QString();
}

TokenDots CodeText::tokenDots() const {
  if (!assemblyLinks_.isEmpty())
    return TokenDots::Join;
  return sourceDialect(dialectOf(representation_, pageLanguage_))
             ? TokenDots::Split
             : TokenDots::Join;
}

std::optional<Address> CodeText::globalReferenceAt(int line, int column) const {
  if (line < 0 || line >= lines_.size() || lines_[line].folded ||
      dialectOf(representation_, pageLanguage_) != Dialect::LLVM)
    return std::nullopt;
  const QString &text = lines_[line].styled.text;
  const auto token = llvmTokenAt(text, column);
  if (!token || token->comment || !token->text.startsWith(QLatin1Char('@')))
    return std::nullopt;
  const auto found = references_.constFind(lines_[line].sourceLine);
  if (found == references_.cend())
    return std::nullopt;
  // A mirror the line reaches at two offsets spells twice: the occurrence
  // picks its reference.
  int occurrence = 0;
  for (const auto &other : llvmTokens(text))
    if (other.begin < token->begin && other.text == token->text &&
        !other.comment)
      ++occurrence;
  std::optional<Address> last;
  for (const auto &reference : *found)
    if (reference.name == token->text) {
      if (occurrence-- == 0)
        return reference.address;
      last = reference.address;
    }
  return last;
}

QString CodeText::globalHoverText(int line, int column) const {
  const auto address = globalReferenceAt(line, column);
  if (!address)
    return {};
  QString text;
  if (const auto declared = declarationLine(tokenAt(line, column))) {
    const auto source = QStringView(source_).split(QLatin1Char('\n'));
    // The comments over the declaration say what the global is: a mirror's
    // image bytes and the offsets this function uses, a function's address.
    int first = *declared;
    while (first > 0 && source.at(first - 1).trimmed().startsWith(u';'))
      --first;
    for (int i = first; i < *declared; ++i) {
      QStringView comment = source.at(i).trimmed().mid(1);
      if (comment.startsWith(u' '))
        comment = comment.mid(1);
      text += comment;
      text += QLatin1Char('\n');
    }
    // A mirror's declaration spells its whole layout.
    constexpr int Shown = 160;
    QString declaration = source.at(*declared).trimmed().toString();
    if (declaration.size() > Shown)
      declaration = declaration.left(Shown - 1) + QChar(0x2026);
    text += declaration + QLatin1Char('\n');
  }
  return text + tr("Double-click to go to %1.")
                    .arg(QStringLiteral("0x") + displayAddress(*address));
}

bool CodeText::showUnresolvedDeclaration(const QString &name) {
  const QString token = std::exchange(unresolvedDeclaration_, QString());
  return !token.isEmpty() && llvmGlobalName(token) == name &&
         goToDeclaration(token);
}

void CodeText::activateLLVMToken() {
  unresolvedDeclaration_.clear();
  if (cursorLine_ < 0 || cursorLine_ >= lines_.size())
    return;
  const auto token =
      llvmTokenAt(lines_[cursorLine_].styled.text, cursorColumn_);
  if (!token)
    return;
  // A comment names image addresses and what the listing calls them there.
  if (token->comment) {
    emit nameActivated(token->text);
    return;
  }
  if (token->text.startsWith(QLatin1Char('@'))) {
    if (const auto address = globalReferenceAt(cursorLine_, cursorColumn_)) {
      emit nameActivated(hexAddress(*address));
      return;
    }
    // The binary may name a global the engine gives no address, such as an
    // import; LLVM's own and NeverD's declarations show in the prelude.
    unresolvedDeclaration_ = token->text;
    emit nameActivated(llvmGlobalName(token->text));
    return;
  }
  goToDeclaration(token->text);
}

const CodeText::Declarations &CodeText::declarations() const {
  if (declarations_)
    return *declarations_;
  // The declared name ends a typedef, before its attributes; a record or
  // macro names itself first; a labeled function names itself before its
  // parameters.
  static const QRegularExpression Typedef(QStringLiteral(
      R"(^\s*typedef\b.*?\b([A-Za-z_]\w*)\s*(?:__attribute__\s*\(\(.*\)\)\s*)?;\s*$)"));
  static const QRegularExpression Record(QStringLiteral(
      R"(^\s*(?:typedef\s+)?(?:struct|union|enum)\s+([A-Za-z_]\w*)\s*\{)"));
  static const QRegularExpression Define(
      QStringLiteral(R"(^\s*#\s*define\s+([A-Za-z_]\w*))"));
  // Attributes and _BitInt widths can both precede the helper's name.
  // An extern with the same prefix still names a symbol in the image.
  static const QRegularExpression Helper(QStringLiteral(
      R"(^\s*static\s+inline\s+[^;{=]*?\b((?:__)?neverd_\w+)\s*\()"));
  static const QRegularExpression Labeled(QStringLiteral(
      R"re(\b([A-Za-z_]\w*)\s*\([^;]*\)\s*__asm__\s*\(\s*"([^"\\]+)"\s*\))re"));
  // A global's address: in the comment above its declaration (decompiled C)
  // or after it (C through LLVM).  The declared name precedes its array
  // bounds and its initializer or the end of the declaration.
  static const QRegularExpression ImageAddress(
      QStringLiteral(R"(^\s*/\*\s*neverd\.image:\s*0x([0-9A-Fa-f]+)\b)"));
  static const QRegularExpression TrailingAddress(
      QStringLiteral(R"(;\s*/\*\s*0x([0-9A-Fa-f]+)\s*\*/\s*$)"));
  static const QRegularExpression Declared(
      QStringLiteral(R"(\b([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*[=;])"));
  auto &found = declarations_.emplace();
  if (dialectOf(representation_, pageLanguage_) == Dialect::LLVM) {
    found.types = llvmDefinitions(source_);
    return found;
  }
  int line = 0;
  std::optional<Address> declaredAt;
  for (const QStringView text : QStringView(source_).split(QLatin1Char('\n'))) {
    const QStringView head = text.trimmed();
    if (const auto marker = ImageAddress.matchView(text); marker.hasMatch()) {
      declaredAt = marker.captured(1).toULongLong(nullptr, 16);
      ++line;
      continue;
    }
    std::optional<Address> address = std::exchange(declaredAt, std::nullopt);
    if (const auto trailing = TrailingAddress.matchView(text);
        !address && trailing.hasMatch() && head.startsWith(u"extern"))
      address = trailing.captured(1).toULongLong(nullptr, 16);
    if (address)
      if (const auto name = Declared.matchView(text);
          name.hasMatch() && !found.objects.contains(name.captured(1)))
        found.objects.insert(name.captured(1), *address);
    if (head.startsWith(u"typedef") || head.startsWith(u"struct") ||
        head.startsWith(u"union") || head.startsWith(u"enum") ||
        head.startsWith(u'#')) {
      for (const auto *pattern : {&Typedef, &Record, &Define})
        if (const auto match = pattern->matchView(text); match.hasMatch()) {
          if (!found.types.contains(match.captured(1)))
            found.types.insert(match.captured(1), line);
          break;
        }
    } else if (head.startsWith(u"static inline ")) {
      if (const auto match = Helper.matchView(head); match.hasMatch())
        found.helpers.tryEmplace(match.captured(1), line);
    } else if (text.contains(u"__asm__")) {
      if (const auto match = Labeled.matchView(text);
          match.hasMatch() && !found.linked.contains(match.captured(1)))
        found.linked.insert(match.captured(1), {line, match.captured(2)});
    }
    ++line;
  }
  return found;
}

std::optional<int> CodeText::declarationLine(const QString &name) const {
  const auto &declared = declarations();
  for (const auto *lines : {&declared.types, &declared.helpers})
    if (const auto found = lines->constFind(name); found != lines->cend())
      return *found;
  return std::nullopt;
}

std::optional<Address> CodeText::objectAddress(const QString &name) const {
  const auto &objects = declarations().objects;
  if (const auto found = objects.constFind(name); found != objects.cend())
    return *found;
  return std::nullopt;
}

std::optional<QString> CodeText::linkedSymbol(const QString &name) const {
  const auto &linked = declarations().linked;
  if (const auto found = linked.constFind(name); found != linked.cend())
    return found->second;
  return std::nullopt;
}

bool CodeText::labelsNameAddresses() const {
  // Only a native function has HighC block labels. A source document can
  // contain the same spelling, for example a Python annotation "L_ABC: int".
  if (!function_)
    return false;
  // LLVM C numbers its labels instead.
  return representation_ == QLatin1String("source") ||
         representation_ == QLatin1String("c") ||
         representation_ == CodeView::fastRepresentation();
}

std::optional<std::pair<Address, int>>
CodeText::addressLabel(const QString &name) const {
  if (!assemblyLinks_.isEmpty() && function_ && cursorLine_ >= 0 &&
      cursorLine_ < lines_.size()) {
    const auto link = assemblyLinks_.constFind(lines_[cursorLine_].sourceLine);
    if (link == assemblyLinks_.cend())
      return std::nullopt;
    if (name != link->token &&
        !(pageLanguage_ == QLatin1String("rust") &&
          name == QStringLiteral("loc_") +
                      QString::number(link->target, 16).toUpper()))
      return std::nullopt;
    auto definition = assemblyDefinitions_.constFind(link->target);
    if (definition == assemblyDefinitions_.cend())
      return std::nullopt;
    return std::pair{link->target, definition.value()};
  }
  if (!labelsNameAddresses() || !name.startsWith(QLatin1String("L_")))
    return std::nullopt;
  int line = 0;
  for (qsizetype start = 0; start < source_.size(); ++line) {
    qsizetype end = source_.indexOf(QLatin1Char('\n'), start);
    if (end < 0)
      end = source_.size();
    if (const auto label =
            labelDefinition(QStringView(source_).mid(start, end - start));
        label && label->first == name)
      return std::pair{label->second, line};
    start = end + 1;
  }
  return std::nullopt;
}

std::optional<Address> CodeText::frameAddress(const QString &name) const {
  if (labelsNameAddresses()) {
    if (const auto record = frameRecordAddress(name))
      return record;
    if (name == QLatin1String("stack_storage") ||
        name == QLatin1String("frame_base"))
      return function_;
  }
  // A projected member still names the same use in the original function.
  // The LLVM C record has no tag to look up and numbers its instance.
  if (offersStackLayout() && library_.hasStackLayout()) {
    if (library_.isStackStorage(name))
      return function_;
    const auto uses = library_.stackUses(name);
    if (!uses)
      return std::nullopt;
    if (cursorLine_ >= 0 && cursorLine_ < lines_.size()) {
      const auto &line = lines_[cursorLine_];
      if (!line.label && !line.addresses.isEmpty() &&
          uses->contains(line.sourceLine))
        return line.addresses.front();
    }
    for (const auto &row : rowLines_)
      if (!row.addresses.isEmpty() &&
          std::binary_search(uses->cbegin(), uses->cend(), row.projectedLine))
        return row.addresses.front();
    return function_;
  }
  // Keep navigation in non-projected HighC records (including Fast).
  if (!labelsNameAddresses())
    return std::nullopt;
  // A member, which the lines from the record's to its closing brace name.
  const QStringView source(source_);
  int line = 0;
  qsizetype start = 0;
  const auto next = [&]() -> std::optional<QStringView> {
    if (start >= source.size())
      return std::nullopt;
    qsizetype end = source.indexOf(QLatin1Char('\n'), start);
    if (end < 0)
      end = source.size();
    const QStringView text = source.mid(start, end - start);
    start = end + 1;
    ++line;
    return text;
  };
  bool inRecord = false, member = false;
  while (const auto text = next()) {
    const QStringView trimmed = text->trimmed();
    if (!inRecord) {
      for (qsizetype at = trimmed.indexOf(u"frame_"); at >= 0;
           at = trimmed.indexOf(u"frame_", at + 1)) {
        qsizetype end = at + 6;
        while (end < trimmed.size() &&
               (trimmed[end].isLetterOrNumber() || trimmed[end] == u'_'))
          ++end;
        if (frameRecordAddress(trimmed.mid(at, end - at)) &&
            trimmed.endsWith(u'{'))
          inRecord = true;
      }
      continue;
    }
    if (trimmed.startsWith(u'}'))
      break;
    member |= containsWord(trimmed, name);
  }
  if (!member)
    return std::nullopt;
  // Where the cursor's line reads or writes it, else the first line after the
  // record that does and that an instruction maps to.
  if (cursorLine_ >= 0 && cursorLine_ < lines_.size() &&
      !lines_[cursorLine_].label && !lines_[cursorLine_].addresses.isEmpty() &&
      containsWord(lines_[cursorLine_].styled.text, name))
    return lines_[cursorLine_].addresses.front();
  while (const auto text = next()) {
    if (!containsWord(*text, name))
      continue;
    for (const auto &value : std::as_const(sourceRows_)) {
      const auto row = value.toMap();
      if (row.value(QStringLiteral("line"), -1).toInt() != line - 1)
        continue;
      for (const auto &address :
           row.value(QStringLiteral("addresses")).toList())
        if (const auto parsed = parseAddress(address.toString()))
          return parsed;
    }
  }
  return function_;
}

bool CodeText::activateLabel(const QString &name) {
  const auto label = addressLabel(name);
  if (!label)
    return false;
  const auto definition = assemblyLinks_.constFind(label->second);
  const auto token =
      definition == assemblyLinks_.cend() ? name : definition->token;
  emit labelActivated(label->first);
  goToLabel(token, label->second, label->first);
  return true;
}

void CodeText::goToLabel(const QString &name, int sourceLine, Address address) {
  if (library_.unfoldSourceLine(sourceLine)) {
    rebuildLines();
    emit foldingChanged();
  }
  const int line =
      library_.hasProjection() ? library_.displayLine(sourceLine) : sourceLine;
  if (line < 0 || line >= lines_.size())
    return;
  highlight_ = name;
  // The disassembly already shows the block.
  const QScopedValueRollback<bool> following(following_, true);
  moveCursor(line, std::max(0, int(lines_[line].styled.text.indexOf(name))),
             false);
  selectedAddress_ = address;
}

bool CodeText::goToDeclaration(const QString &name) {
  const auto source = declarationLine(name);
  if (!source || loading_)
    return false;
  // Keep the call in source coordinates before opening the prelude changes
  // every displayed line below it. A click on the definition is not a jump.
  std::optional<HelperPlace> origin;
  if (function_ && declarations().helpers.contains(name) &&
      lines_[cursorLine_].sourceLine != *source)
    origin = currentHelperPlace();
  if (hasPrelude() && preludeFolded() &&
      *source < prelude_.value("lines").toInteger(0))
    setPreludeFolded(false);
  if (hasEpilogue() && epilogueFolded() && *source >= epilogueLine())
    setEpilogueFolded(false);
  const int line =
      library_.hasProjection() ? library_.displayLine(*source) : *source;
  if (line < 0 || line >= lines_.size())
    return false;
  if (origin) {
    helperForward_.clear();
    if (helperBack_.size() ==
        qsizetype(::neverd::limits::gui::kDisassemblyViewMaxHistory))
      helperBack_.removeFirst();
    helperBack_.append(*origin);
  }
  highlight_ = name;
  const int column = std::max(0, int(lines_[line].styled.text.indexOf(name)));
  moveCursor(line, column, false);
  revealColumns(line, column, column + int(name.size()));
  return true;
}

void CodeText::wheelEvent(QWheelEvent *event) {
  if (wheel_.zoomCodeFont(*event, lineHeight_))
    return;
  const QPoint delta = wheel_.scroll(*event, lineHeight_);
  verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
  horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
  // The selection a drag makes follows the text the wheel scrolls.
  if (selecting_ && (event->buttons() & Qt::LeftButton))
    dragTo(dragPoint_);
}

void CodeText::contextMenuEvent(QContextMenuEvent *event) {
  emit contextMenuRequested(event->globalPos());
}

//===----------------------------------------------------------------------===//
// CodeView
//===----------------------------------------------------------------------===//

QString CodeView::titleOf(const QString &representation) {
  if (const auto *entry = representationOf(representation))
    return QCoreApplication::translate("Representations", entry->title);
  return representation;
}

QString CodeView::iconNameOf(const QString &representation) {
  if (const auto *entry = representationOf(representation))
    return QString::fromLatin1(entry->iconName);
  return QStringLiteral("ir");
}

bool CodeView::isSource(const QString &representation) {
  // Fast pseudocode reads as C but carries none of the source's names,
  // types or edits.
  if (representation == fastRepresentation())
    return false;
  const auto *entry = representationOf(representation);
  return entry &&
         (sourceDialect(entry->dialect) || entry->dialect == Dialect::Source);
}

bool CodeView::offersFast(const QString &representation) {
  return representation == pseudocodeRepresentation() ||
         representation == QLatin1String("c");
}

QString CodeView::shownRepresentation() const {
  const QString chosen = representation();
  if (assembly_->isChecked() && offersAssembly()) {
    const bool att = SourceDefaults::assemblyATT(session_.format());
    if (chosen == QLatin1String("c"))
      return att ? QStringLiteral("asm-c-att") : QStringLiteral("asm-c");
    return att ? QStringLiteral("asm-att") : QStringLiteral("asm");
  }
  if (session_.format() == QLatin1String("Plugin") || !offersFast(chosen) ||
      !SourceDefaults::instance().fast() || !fastReads_)
    return chosen;
  return fastRepresentation();
}

bool CodeView::offersAssembly() const {
  return !documentBar_ && offersFast(representation()) &&
         session_.format() != QLatin1String("Plugin") &&
         InstructionInspectorDialog::liftsInstructions(session_);
}

void CodeView::switchAssembly() {
  if (const auto function = text_->function()) {
    const auto address = text_->currentAddress();
    const auto next = shownRepresentation();
    std::optional<QJsonObject> options;
    if (assembly_->isChecked()) {
      if (isSource(text_->representation()))
        beforeAssembly_ = SourceReading{*function, text_->representation(),
                                        text_->sourceOptions()};
    } else if (beforeAssembly_ && beforeAssembly_->function == *function &&
               beforeAssembly_->representation == next) {
      options = beforeAssembly_->options;
    }
    text_->load(*function, next, options);
    if (address)
      text_->selectAddress(*address);
  }
  if (!assembly_->isChecked())
    beforeAssembly_.reset();
  updateStatus();
}

void CodeView::showAgain() {
  if (const auto function = text_->function())
    text_->load(*function, shownRepresentation());
  updateStatus();
}

QString CodeView::chosenLanguage() const {
  const auto *entry = representationOf(representation());
  if (!entry || entry->dialect != Dialect::Source ||
      (text_->representation() != representation() &&
       !sdk::isAssemblyView(text_->representation().toStdString())))
    return {};
  // Language names are the same in every translation; C, the common case,
  // goes without saying.
  const QString language = text_->language();
  if (language == QLatin1String("cpp"))
    return QStringLiteral("C++");
  if (language == QLatin1String("rust"))
    return QStringLiteral("Rust");
  if (language == QLatin1String("go"))
    return QStringLiteral("Go");
  if (language == QLatin1String("java"))
    return QStringLiteral("Java");
  if (language == "javascript")
    return QStringLiteral("JavaScript");
  if (language == "jsx" || language == "tsx" || language == "html" ||
      language == "css")
    return language.toUpper();
  if (language == QLatin1String("lua"))
    return QStringLiteral("Lua");
  if (language == QLatin1String("python"))
    return QStringLiteral("Python");
  return {};
}

namespace {

/// At split-pane widths keep the selector and lock, dropping the mode
/// captions together. A different translation can cross the boundary
/// without a resize; use the labels, not the current compact widths.
class CodeToolRow final : public QWidget {
public:
  CodeToolRow(QComboBox *selector, QList<QToolButton *> modes,
              QToolButton *lock, QWidget *parent)
      : QWidget(parent), selector_(selector), modes_(std::move(modes)),
        lock_(lock) {
    namespace config = ::neverd::limits::gui_config;
    bar_ = new QBoxLayout(QBoxLayout::LeftToRight, this);
    bar_->setContentsMargins(4, 2, 4, 2);
    bar_->setSpacing(config::kCodeViewSelectorGap);
    bar_->addWidget(selector);
    auto *bar = new QHBoxLayout;
    bar->setSpacing(0);
    bar_->addLayout(bar, 1);
    const auto addTool = [bar](QToolButton *button) {
      constexpr int side = config::kWorkbenchStyleSmallIconSize;
      button->setIconSize(QSize(side, side));
      button->setMinimumSize(config::kRowToolTarget, config::kRowToolTarget);
      bar->addWidget(button);
    };
    for (auto *button : modes_)
      addTool(button);
    bar->addStretch(1);
    addTool(lock);
    makeDocumentHeader(*this);
  }

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::Resize ||
        event->type() == QEvent::LayoutRequest) {
      namespace config = ::neverd::limits::gui_config;
      int room = rect().marginsRemoved(bar_->contentsMargins()).width() -
                 selector_->sizeHint().width() - bar_->spacing() -
                 std::max(lock_->sizeHint().width(), config::kRowToolTarget);
      int compact = room;
      for (const auto *button : modes_) {
        if (button->isHidden())
          continue;
        const auto metrics = button->fontMetrics();
        compact -= config::kRowToolTarget;
        room -= config::kRowToolTarget +
                metrics.horizontalAdvance(button->text()) +
                metrics.horizontalAdvance(QStringLiteral("  "));
      }
      // At the narrowest split width put the whole group below the
      // selector rather than losing the last buttons off the edge.
      const auto direction =
          compact < 0 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
      if (bar_->direction() != direction)
        bar_->setDirection(direction);
      const auto style =
          room < 0 ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
      for (auto *button : modes_)
        if (button->toolButtonStyle() != style)
          button->setToolButtonStyle(style);
    }
    return QWidget::event(event);
  }

private:
  QBoxLayout *bar_;
  QComboBox *selector_;
  QList<QToolButton *> modes_;
  QToolButton *lock_;
};

/// One quiet strip. The pointer previews the command hue; checking a
/// mode or holding its menu open brings it to full strength. Leave the
/// button face and keyboard focus ring to the workbench style.
class CodeModeButton final : public QToolButton {
public:
  CodeModeButton(const QString &name, QWidget *parent)
      : QToolButton(parent), preview_(gui::icon(name, IconUse::Family)),
        active_(gui::icon(name)) {
    setAutoRaise(true);
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setIcon(gui::icon(name, IconUse::Mode));
  }

protected:
  void initStyleOption(QStyleOptionToolButton *option) const override {
    QToolButton::initStyleOption(option);
    const auto state = option->state;
    if (!(state & QStyle::State_Enabled))
      return;
    if (state & QStyle::State_Sunken)
      option->icon = active_;
    else if (!(state & QStyle::State_On) && (state & QStyle::State_MouseOver))
      option->icon = preview_;
  }

private:
  QIcon preview_, active_;
};

} // namespace

CodeView::CodeView(Session &session, const QString &representation,
                   QWidget *parent)
    : QWidget(parent), session_(session), selector_(new QComboBox(this)),
      fast_(new CodeModeButton(QStringLiteral("source_fast"), this)),
      assembly_(new CodeModeButton(QStringLiteral("source_assembly"), this)),
      stackLayout_(new CodeModeButton(QStringLiteral("source_stack"), this)),
      fold_(new CodeModeButton(QStringLiteral("function_library"), this)),
      lock_(new QToolButton(this)),
      optimize_(new CodeModeButton(QStringLiteral("source_optimize"), this)),
      status_(new QLabel(this)), text_(new CodeText(session, this)) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  // A toolbar choice beside Fast and Optimization, not a form field.
  selector_->setFrame(false);
  selector_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  selector_->addItem(QString(), representation);
  updateRepresentations();
  // Fast pseudocode in place of Pseudocode and C, off unless Options >
  // General starts with it: the fast text is less exact than the full
  // decompilation. The toggle's quiet fill marks it while it is on, and a
  // representation it does not apply to hides the toggle.
  fast_->setObjectName(QStringLiteral("codeFastMode"));
  fast_->setCheckable(true);
  assembly_->setObjectName(QStringLiteral("codeAssemblyMode"));
  assembly_->setCheckable(true);
  stackLayout_->setObjectName(QStringLiteral("codeStackLayout"));
  stackLayout_->setCheckable(true);
  fold_->setObjectName(QStringLiteral("codeFoldLibrary"));
  fold_->setCheckable(true);
  fold_->setVisible(false);
  lock_->setCheckable(true);
  lock_->setAutoRaise(true);
  // The padlock closes while the function is kept, as the floating windows'
  // does; no fill repeats the state.
  lock_->setProperty("glyphToggle", true);
  lock_->setIcon(toolIcon(QStringLiteral("lock_open")));
  connect(lock_, &QToolButton::toggled, lock_, [this](bool locked) {
    lock_->setIcon(locked ? icon(QStringLiteral("lock"))
                          : toolIcon(QStringLiteral("lock_open")));
  });
  lock_->setObjectName(QStringLiteral("codeLock"));
  optimize_->setObjectName(QStringLiteral("sourceOptimization"));
  optimize_->setPopupMode(QToolButton::InstantPopup);
  auto *optimizationMenu = new QMenu(optimize_);
  optimize_->setMenu(optimizationMenu);
  connect(optimizationMenu, &QMenu::aboutToShow, this,
          [this, optimizationMenu] {
            optimizationMenu->clear();
            addSourceActions(*optimizationMenu);
          });
  layout->addWidget(new CodeToolRow(
      selector_, {fast_, assembly_, stackLayout_, fold_, optimize_}, lock_,
      this));
  layout->addWidget(text_, 1);
  status_->setObjectName(QStringLiteral("codeStatus"));
  makeStatusLine(*status_);
  layout->addWidget(status_);
  connect(selector_, &QComboBox::currentIndexChanged, this, [this] {
    const auto name = selector_->currentData().toString();
    if (text_->function())
      text_->load(*text_->function(), shownRepresentation());
    emit representationChanged(name);
    updateStatus();
  });
  // One mode for every pseudocode window: the toggle of one sets it, and
  // each window shows its function again as the mode now has it.
  connect(fast_, &QToolButton::toggled, this,
          [](bool on) { SourceDefaults::instance().setFast(on); });
  connect(assembly_, &QToolButton::toggled, this, &CodeView::switchAssembly);
  connect(&SourceDefaults::instance(), &SourceDefaults::assemblyChanged, this,
          [this] {
            if (assembly_->isChecked() && offersAssembly() &&
                shownRepresentation() != text_->representation())
              switchAssembly();
          });
  connect(stackLayout_, &QToolButton::clicked, &SourceDefaults::instance(),
          &SourceDefaults::setStackLayout);
  connect(&SourceDefaults::instance(), &SourceDefaults::stackLayoutChanged,
          this, &CodeView::updateStatus);
  connect(&SourceDefaults::instance(), &SourceDefaults::fastChanged, this,
          [this] {
            if (offersFast(this->representation()) && !assembly_->isChecked())
              showAgain();
            else
              updateStatus();
          });
  connect(text_, &CodeText::fastDeclined, this, [this](const QString &reason) {
    fastReads_ = false;
    fastRefusal_ = reason;
    showAgain();
  });
  connect(&session_, &Session::opened, this, [this] {
    const QSignalBlocker blocker(assembly_);
    assembly_->setChecked(false);
    beforeAssembly_.reset();
    fastReads_ = true;
    fastRefusal_.clear();
    updateStatus();
  });
  connect(&session_, &Session::opened, this, &CodeView::updateRepresentations);
  connect(&session_, &Session::unloaded, this,
          &CodeView::updateRepresentations);
  connect(text_, &CodeText::statusChanged, this, &CodeView::updateStatus);
  connect(text_, &CodeText::languageChanged, this, &CodeView::languageChanged);
  connect(fold_, &QToolButton::toggled, text_, &CodeText::setFolded);
  connect(text_, &CodeText::foldingChanged, this, [this] {
    stackLayout_->setChecked(text_->stackLayoutVisible());
    fold_->setVisible(text_->foldableCount() > 0);
    const QSignalBlocker blocker(fold_);
    fold_->setChecked(text_->libraryFolded());
  });
  keepTranslated(*this, [this] {
    // Relabel the existing choices. Changing the index would start another
    // read and could discard the current selection or folding state.
    const QSignalBlocker blocker(selector_);
    for (int i = 0; i < selector_->count(); ++i)
      selector_->setItemText(i, titleOf(selector_->itemData(i).toString()));
    fast_->setText(tr("Fast"));
    assembly_->setText(tr("Assembly only"));
    assembly_->setToolTip(
        tr("Show the function's original instructions as inline "
           "assembly, or as a comment block in Go. For reading only."));
    stackLayout_->setText(tr("Stack layout"));
    stackLayout_->setToolTip(
        tr("Show stack storage and padding. Copy and export "
           "keep the full code."));
    fold_->setText(tr("Fold library code"));
    fold_->setToolTip(tr("Show each recognized library operation as a one-line "
                         "summary; copy and export keep the full code."));
    lock_->setToolTip(tr("Keep this function while the disassembly moves on"));
    lock_->setAccessibleName(lock_->toolTip());
    optimize_->setText(tr("Optimization"));
    optimize_->setToolTip(tr("Transform the current function"));
    text_->retranslatePage();
    updateStatus();
  });
}

void CodeView::addOptimizationMenu(QMenu &parent) {
  if (optimize_->isHidden() || !optimize_->isEnabled())
    return;
  auto *menu = parent.addMenu(optimize_->icon(), optimize_->text());
  menu->setObjectName(QStringLiteral("codeOptimization"));
  addSourceActions(*menu);
}

void CodeView::addSourceActions(QMenu &menu) {
  if (!isSource(representation()) || !text_->function())
    return;
  if (session_.recoversInterpreterSource() &&
      (representation() == QLatin1String("c") ||
       representation() == QLatin1String("source") ||
       representation() == QLatin1String("llvmc"))) {
    const auto Start = [this](const QJsonObject &Options) {
      text_->setSourceOptions({{"interpreter_recovery", Options}});
    };
    auto *Recover = menu.addAction(icon(QStringLiteral("source_control_flow")),
                                   tr("Recover interpreter function"));
    Recover->setObjectName(QStringLiteral("sourceInterpreterRecovery"));
    connect(Recover, &QAction::triggered, this, [this, Start] {
      Start(text_->recoveryOptions().isEmpty()
                ? InterpreterRecoveryDialog::defaults()
                : text_->recoveryOptions());
    });
    auto *Configure = menu.addAction(icon(QStringLiteral("options")),
                                     tr("Interpreter recovery options…"));
    Configure->setObjectName(
        QStringLiteral("sourceInterpreterRecoveryOptions"));
    connect(Configure, &QAction::triggered, this, [this, Start] {
      InterpreterRecoveryDialog Dialog(text_->recoveryOptions(), this);
      if (Dialog.exec() == QDialog::Accepted)
        Start(Dialog.options());
    });
    auto *Report = menu.addAction(icon(QStringLiteral("extensions_tasks")),
                                  tr("Interpreter recovery report…"));
    Report->setObjectName(QStringLiteral("sourceInterpreterRecoveryReport"));
    Report->setEnabled(!text_->recoveryReport().isEmpty());
    connect(Report, &QAction::triggered, this, [this] {
      InterpreterRecoveryDialog::showReport(text_->recoveryReport(), this);
    });
    if (text_->sourceOptions().contains("interpreter_recovery")) {
      auto *Ordinary = menu.addAction(icon(QStringLiteral("pseudocode")),
                                      tr("Return to ordinary source"));
      Ordinary->setObjectName(QStringLiteral("sourceInterpreterOrdinary"));
      connect(Ordinary, &QAction::triggered, this, [this] {
        text_->setSourceOptions(text_->defaultSourceOptions());
      });
      // Expression transformations operate on ordinary source views. Do not
      // present them as transformations of a different recovered document.
      return;
    }
    menu.addSeparator();
  }
  auto *symbolic = menu.addAction(icon(QStringLiteral("source_symbolic")),
                                  tr("Symbolic simplification"));
  symbolic->setObjectName(QStringLiteral("sourceSymbolic"));
  symbolic->setCheckable(true);
  symbolic->setChecked(text_->sourceOptions().value("symbolic").toBool());
  connect(symbolic, &QAction::triggered, this, [this](bool enabled) {
    auto options = text_->sourceOptions();
    if (enabled)
      options["symbolic"] = true;
    else
      options.remove("symbolic");
    text_->setSourceOptions(options);
  });
  // The default every function opens with, kept for later sessions.
  auto *every =
      menu.addAction(icon(QStringLiteral("source_symbolic_every")),
                     tr("Symbolic simplification for every function"));
  every->setObjectName(QStringLiteral("sourceSymbolicEvery"));
  every->setCheckable(true);
  every->setChecked(SourceDefaults::instance().symbolic());
  connect(every, &QAction::triggered, this, [](bool enabled) {
    SourceDefaults::instance().setSymbolic(enabled);
  });
  if (representation() == QLatin1String("llvmc")) {
    auto *recovery = menu.addAction(icon(QStringLiteral("source_control_flow")),
                                    tr("Recover LLVM control flow"));
    recovery->setObjectName(QStringLiteral("sourceLLVMControlFlow"));
    recovery->setCheckable(true);
    recovery->setChecked(
        text_->sourceOptions().value("llvm_control_flow").toBool(true));
    connect(recovery, &QAction::triggered, this, [this](bool enabled) {
      auto options = text_->sourceOptions();
      if (enabled)
        options.remove("llvm_control_flow");
      else
        options["llvm_control_flow"] = false;
      text_->setSourceOptions(options);
    });
    auto *levels = menu.addMenu(icon(QStringLiteral("source_optimize")),
                                tr("LLVM optimization"));
    auto *group = new QActionGroup(levels);
    const auto selected = text_->sourceOptions()
                              .value("llvm_optimization")
                              .toString(QStringLiteral("O2"));
    for (const auto &level : {QStringLiteral("basic"), QStringLiteral("O0"),
                              QStringLiteral("O1"), QStringLiteral("O2"),
                              QStringLiteral("O3"), QStringLiteral("custom")}) {
      auto *action = levels->addAction(
          level == QLatin1String("basic")    ? tr("Basic cleanup")
          : level == QLatin1String("O2")     ? tr("O2 (default)")
          : level == QLatin1String("custom") ? tr("Choose passes…")
                                             : level);
      action->setObjectName(QStringLiteral("sourceLLVM_") + level);
      action->setCheckable(true);
      action->setChecked(selected == level);
      group->addAction(action);
      connect(action, &QAction::triggered, this, [this, level] {
        auto options = text_->sourceOptions();
        if (level == QLatin1String("custom")) {
          QDialog dialog(this);
          dialog.setWindowTitle(tr("LLVM passes for this function"));
          auto *layout = new QVBoxLayout(&dialog);
          auto *note =
              new QLabel(tr("Choose scalar cleanup passes. Symbolic "
                            "simplification is controlled separately."),
                         &dialog);
          note->setWordWrap(true);
          layout->addWidget(note);
          const auto selectedPasses = options.value("llvm_passes").toArray();
          QVector<QCheckBox *> boxes;
          for (const auto &pass :
               {QStringLiteral("instcombine"), QStringLiteral("early-cse"),
                QStringLiteral("simplifycfg"), QStringLiteral("dce")}) {
            auto *box = new QCheckBox(pass, &dialog);
            box->setChecked(!options.contains("llvm_passes") ||
                            selectedPasses.contains(pass));
            boxes.push_back(box);
            layout->addWidget(box);
          }
          auto *buttons = new QDialogButtonBox(
              QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
          connect(buttons, &QDialogButtonBox::accepted, &dialog,
                  &QDialog::accept);
          connect(buttons, &QDialogButtonBox::rejected, &dialog,
                  &QDialog::reject);
          layout->addWidget(buttons);
          const auto function = text_->function();
          const auto epoch = session_.epoch();
          if (dialog.exec() != QDialog::Accepted ||
              text_->function() != function || session_.epoch() != epoch ||
              representation() != QLatin1String("llvmc"))
            return;
          QJsonArray passes;
          for (auto *box : boxes)
            if (box->isChecked())
              passes.append(box->text());
          options["llvm_passes"] = passes;
        } else {
          options.remove("llvm_passes");
        }
        if (level == QLatin1String("O2"))
          options.remove("llvm_optimization");
        else
          options["llvm_optimization"] = level;
        text_->setSourceOptions(options);
      });
    }
  }
  auto *reset = menu.addAction(icon(QStringLiteral("undo")),
                               tr("Restore default source"));
  reset->setObjectName(QStringLiteral("sourceDefault"));
  reset->setEnabled(text_->sourceOptions() != text_->defaultSourceOptions());
  connect(reset, &QAction::triggered, this,
          [this] { text_->setSourceOptions(text_->defaultSourceOptions()); });
  auto *cancel = menu.addAction(icon(QStringLiteral("cancel")),
                                tr("Cancel transformation"));
  cancel->setObjectName(QStringLiteral("sourceCancel"));
  cancel->setEnabled(text_->loading());
  connect(cancel, &QAction::triggered, text_, &CodeText::cancelTransformation);
}

void CodeView::updateRepresentations() {
  // Pseudocode reads each function in its program's languages: C, and the
  // C++, Rust or Go a function was written in. C beside it is the one other
  // choice, for a program with another language; until a program says, it
  // stays.
  const auto pseudocode =
      session_.metadata().value("language").toObject().value("pseudocode");
  const bool otherLanguage =
      !pseudocode.isArray() || pseudocode.toArray().size() > 1;
  // Fast pseudocode is the Fast toggle's, not a choice of its own.
  const auto offered = [&](const Representation &entry) {
    if (session_.format() == QLatin1String("Plugin")) {
      const auto stage = QLatin1String(entry.name);
      return stage == QLatin1String("source") ||
             stage == QLatin1String("low") || stage == QLatin1String("llvmc");
    }
    return QLatin1String(entry.name) != fastRepresentation() &&
           (otherLanguage || QLatin1String(entry.name) != QLatin1String("c"));
  };
  const QString current = selector_->currentData().toString();
  {
    const QSignalBlocker blocker(selector_);
    selector_->clear();
    for (const auto &entry : Representations)
      if (offered(entry))
        selector_->addItem(
            QCoreApplication::translate("Representations", entry.title),
            QString::fromLatin1(entry.name));
  }
  const int index = selector_->findData(current);
  {
    const QSignalBlocker blocker(selector_);
    selector_->setCurrentIndex(index);
  }
  // A view the program does not offer shows Pseudocode instead.
  if (index < 0)
    selector_->setCurrentIndex(selector_->findData(pseudocodeRepresentation()));
}

void CodeView::showFunction(Address function, bool refresh) {
  const QString shown = shownRepresentation();
  // The fast text keeps no analysis of the function for a refresh to drop.
  text_->load(function, shown, std::nullopt,
              refresh && shown != fastRepresentation());
}

void CodeView::setDocumentBar(QWidget *bar) {
  if (documentBar_ == bar)
    return;
  if (documentBar_)
    documentBar_->hide();
  documentBar_ = bar;
  selector_->parentWidget()->setVisible(!bar);
  if (bar) {
    setRepresentation(pseudocodeRepresentation());
    if (layout()->indexOf(bar) < 0)
      static_cast<QVBoxLayout *>(layout())->insertWidget(0, bar);
    bar->show();
  }
  updateStatus();
}

void CodeView::setRepresentation(const QString &representation) {
  const int index = selector_->findData(representation);
  if (index >= 0)
    selector_->setCurrentIndex(index);
}

QString CodeView::representation() const {
  return selector_->currentData().toString();
}

void CodeView::updateStatus() {
  if (documentBar_) {
    status_->setText(text_->status());
    return;
  }
  const bool processor = session_.format() == QLatin1String("Plugin");
  assembly_->setVisible(offersAssembly());
  const bool assembly = assembly_->isChecked() && offersAssembly();
  fast_->setVisible(!processor && offersFast(representation()));
  stackLayout_->setVisible(!processor && text_->offersStackLayout());
  stackLayout_->setChecked(text_->stackLayoutVisible());
  fast_->setEnabled(fastReads_ && !assembly);
  {
    const QSignalBlocker blocker(fast_);
    fast_->setChecked(fastReads_ && !assembly &&
                      SourceDefaults::instance().fast());
  }
  fast_->setToolTip(
      fastReads_
          ? tr("Fast pseudocode for reading, ready for every function at "
               "once but less exact than the full decompilation, which "
               "recovers types and names and takes edits.")
          : tr("Fast pseudocode does not read this program: %1")
                .arg(workerDiagnostic(fastRefusal_)));
  const QString status = text_->status();
  const QString note = !assembly && !fastReads_ &&
                               offersFast(representation()) &&
                               SourceDefaults::instance().fast()
                           ? fast_->toolTip()
                           : QString();
  status_->setText(note.isEmpty()     ? status
                   : status.isEmpty() ? note
                                      : note + QStringLiteral(" · ") + status);
  // The transformations work on the full decompilation.
  optimize_->setVisible(!processor && isSource(shownRepresentation()));
  optimize_->setEnabled(text_->function().has_value());
}

bool CodeView::locked() const { return lock_->isChecked(); }

} // namespace neverd::gui
