//===- SourceSyntax.cpp - File preview and Markdown tokens ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the workbench vocabulary without depending on its Widgets application.
//===----------------------------------------------------------------------===//
#include "SourceSyntax.h"

#include "Config.h"

#include <QColor>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <utility>

namespace neverd::harness::syntax {
namespace {
// The picker, file detection and fenced language aliases share one list.
// Only the suffix column participates in file name matching.
struct Language {
  QString Id;
  QString Name;
  QString Suffixes;
  QString Aliases;
};
const Language Languages[] = {
    {"asm", "Assembly", "asm s inc nasm", "assembly x86asm arm"},
    {"c", "C", "c", ""},
    {"cpp", "C++", "cpp h hpp cc cxx hxx hh inl ipp cu cuh", "c++ cxx"},
    {"csharp", "C#", "cs csx", "c#"},
    {"cmake", "CMake", "cmake", ""},
    {"css", "CSS", "css scss less", ""},
    {"dart", "Dart", "dart", ""},
    {"diff", "Diff", "diff patch", ""},
    {"dockerfile", "Dockerfile", "dockerfile", "docker"},
    {"go", "Go", "go", "golang"},
    {"html", "HTML", "html htm xhtml vue svelte", ""},
    {"ini", "INI", "ini cfg conf properties env", "dotenv"},
    {"java", "Java", "java", ""},
    {"javascript", "JavaScript", "js mjs cjs jsx", "node nodejs"},
    {"json", "JSON", "json jsonl ndjson ipynb geojson", ""},
    {"jsonc", "JSONC", "jsonc json5 code-workspace", ""},
    {"kotlin", "Kotlin", "kt kts", ""},
    {"lua", "Lua", "lua luau", ""},
    {"make", "Makefile", "mk mak", "makefile"},
    {"markdown", "Markdown", "md markdown mdown mkd", ""},
    {"objc", "Objective-C", "m mm", "objective-c obj-c"},
    {"perl", "Perl", "pl pm", ""},
    {"php", "PHP", "php phtml", ""},
    {"powershell", "PowerShell", "ps1 psm1 psd1", "pwsh"},
    {"python", "Python", "py pyw pyi pyx", "python2 python3 py3"},
    {"qml", "QML", "qml", ""},
    {"r", "R", "r", "rscript"},
    {"ruby", "Ruby", "rb rake gemspec", ""},
    {"rust", "Rust", "rs", ""},
    {"sh", "Shell", "sh bash zsh ksh fish", "shell shellscript dash"},
    {"sql", "SQL", "sql ddl", ""},
    {"swift", "Swift", "swift", ""},
    {"toml", "TOML", "toml", ""},
    {"typescript", "TypeScript", "ts tsx mts cts", ""},
    {"xml", "XML", "xml svg plist ui qrc xsd xsl csproj", ""},
    {"yaml", "YAML", "yaml yml", ""},
};

const QHash<QString, QString> &suffixes() {
  static const auto map = [] {
    QHash<QString, QString> result;
    for (const auto &language : Languages)
      for (const auto &suffix : language.Suffixes.split(' '))
        result.insert(suffix, language.Id);
    return result;
  }();
  return map;
}
} // namespace

int columnPosition(const QTextBlock &block, int column) {
  if (!block.isValid() || column < 1 || column > block.length())
    return -1;
  if (column == 1)
    return block.position();
  const int offset = column - 1;
  const auto *layout = block.layout();
  return block.position() + (layout->isValidCursorPosition(offset)
                                 ? offset
                                 : layout->previousCursorPosition(offset));
}

// Collect only logical lines that intersect the viewport, wrapped or not.
QVariantList lineOffsets(const QTextDocument &document, int first, int last) {
  QVariantList result;
  for (auto block = document.findBlock(first);
       block.isValid() && block.position() <= last; block = block.next())
    result.append(QVariantMap{{"number", block.blockNumber() + 1},
                              {"position", block.position()},
                              {"end", block.position() + block.length() - 1}});
  return result;
}

QVariantList languages() {
  QVariantList result;
  for (const auto &language : Languages)
    result.append(
        QVariantMap{{"id", language.Id},
                    {"name", language.Name},
                    {"detail", "." + language.Suffixes.section(' ', 0, 0)},
                    {"aliases", language.Suffixes + ' ' + language.Aliases}});
  return result;
}

QString fence(const QString &label) {
  static const auto aliases = [] {
    auto result = suffixes();
    for (const auto &language : Languages) {
      result.insert(language.Id, language.Id);
      for (const auto &alias : language.Aliases.split(' ', Qt::SkipEmptyParts))
        result.insert(alias, language.Id);
    }
    return result;
  }();
  return aliases.value(label.section(' ', 0, 0).toLower());
}

QString detect(const QString &fileName, const QString &source) {
  const auto name = QFileInfo(fileName).fileName().toLower();
  static const QHash<QString, QString> special{{"cmakelists.txt", "cmake"},
                                               {"makefile", "make"},
                                               {"gnumakefile", "make"},
                                               {"dockerfile", "dockerfile"},
                                               {"containerfile", "dockerfile"},
                                               {"gemfile", "ruby"},
                                               {"rakefile", "ruby"},
                                               {".editorconfig", "ini"},
                                               {".gitconfig", "ini"},
                                               {".bashrc", "sh"},
                                               {".zshrc", "sh"},
                                               {".profile", "sh"},
                                               {".bash_profile", "sh"},
                                               {".npmrc", "ini"}};
  if (const auto file = special.value(name); !file.isEmpty())
    return file;
  if (name.startsWith(".env."))
    return "ini";
  if (name.startsWith("dockerfile."))
    return "dockerfile";
  const auto suffix = QFileInfo(name).suffix();
  // Qt translations and TypeScript share a suffix. Only a signature
  // at the start of the document should override the default.
  const auto prefix =
      QStringView(source).left(kSourceLanguageProbeCharacters).trimmed();
  if (suffix == "ts" &&
      (prefix.startsWith(u"<?xml") || prefix.startsWith(u"<!DOCTYPE TS")))
    return "xml";
  if (const auto match = suffixes().value(suffix); !match.isEmpty())
    return match;

  // A shebang is text, never a command.
  if (prefix.startsWith(u"#!")) {
    static const QRegularExpression interpreter(QStringLiteral(
        R"(^#![ \t]*(?:\S*/)?(?:env[ \t]+(?:-S[ \t]+)?)?([\w+-]+))"));
    const auto tool = interpreter.matchView(prefix).captured(1).toLower();
    if (const auto id = fence(tool); !id.isEmpty())
      return id;
  }
  if (prefix.startsWith(u"<?xml"))
    return "xml";
  if (prefix.startsWith(u"<!doctype html", Qt::CaseInsensitive) ||
      prefix.startsWith(u"<html", Qt::CaseInsensitive))
    return "html";
  if (prefix.startsWith(u"diff --git") ||
      (prefix.startsWith(u"--- ") && prefix.contains(u"\n+++ ")))
    return "diff";
  static const QRegularExpression json(QStringLiteral(R"(^\[?\s*\{\s*")"));
  if (json.matchView(prefix).hasMatch())
    return "json";
  static const QRegularExpression python(
      QStringLiteral(
          R"(^(?:from\s+[\w.]+\s+import |(?:async )?def\s+\w+\(|import\s+\w+\s*$))"),
      QRegularExpression::MultilineOption);
  if (python.matchView(prefix).hasMatch())
    return "python";
  if (prefix.startsWith(u"#include"))
    return "cpp";
  if (prefix.startsWith(u"<?php"))
    return "php";
  return suffix == "txt" || suffix == "log" ? "plain" : "generic";
}

namespace {
using Vocabulary = QHash<QString, QString>;

const Vocabulary &wordsFor(const QString &id) {
  static const auto languages = [] {
    QHash<QString, Vocabulary> words;
#define NEVERD_TYPE_SOURCE_KEYWORD(Language, Word)                             \
  words[Language][Word] = "keyword";
#define NEVERD_TYPE_SOURCE_BUILTIN(Language, Word)                             \
  words[Language][Word] = "type";
#include "TypeSourceVocabulary.def"
#define NEVERD_C_CONTROL(Word) words["c"][Word] = "control";
#define NEVERD_C_KEYWORD(Word) words["c"][Word] = "keyword";
#define NEVERD_C_TYPE(Word) words["c"][Word] = "type";
#define NEVERD_GO_CONTROL(Word) words["go"][Word] = "control";
#define NEVERD_GO_KEYWORD(Word) words["go"][Word] = "keyword";
#define NEVERD_RUST_CONTROL(Word) words["rust"][Word] = "control";
#define NEVERD_RUST_KEYWORD(Word) words["rust"][Word] = "keyword";
#include "CodeVocabulary.def"
    const auto add = [&](const QString &ids, const QString &role,
                         const QString &list) {
      for (const auto &language : ids.split(' '))
        for (const auto &word : list.split(' '))
          words[language][word] = role;
    };
    const QString objects = "cpp csharp java kotlin dart swift php";
    add(objects + " javascript", "keyword",
        "class static public private protected new this interface extends "
        "implements abstract final override enum const super void");
    add(objects +
            " javascript python ruby perl powershell rust go lua r generic",
        "control", "if else for while return break");
    add(objects + " javascript", "control",
        "switch case default continue try catch throw finally");
    add("cpp", "keyword",
        "auto namespace using template typename nullptr virtual operator "
        "delete "
        "friend constexpr noexcept static_cast dynamic_cast reinterpret_cast");
    words["cpp"].insert(words["c"]);
    words["objc"] = words["cpp"];
    add("csharp", "keyword",
        "namespace using var string object bool out ref async get set");
    add("java kotlin", "keyword", "package import throws");
    add("java csharp kotlin", "type",
        "int long short byte char double float boolean");
    add("kotlin swift", "keyword",
        "fun func var val let object data protocol struct");
    add("javascript", "keyword",
        "function var let const async typeof undefined");
    add("javascript python", "control", "from import as await yield");
    add("javascript", "control", "export of in");
    words["qml"] = words["javascript"];
    add("qml", "keyword", "id property readonly required signal alias default");
    words["typescript"] = words["javascript"];
    add("typescript", "keyword", "type namespace declare readonly keyof infer");
    add("typescript", "type", "string number any unknown boolean never object");
    add("python", "keyword", "async global nonlocal del");
    add("python", "control",
        "with in try except finally raise elif continue match case");
    add("python", "type",
        "str int float bool bytes dict list tuple set object");
    add("ruby", "keyword", "def class module attr_reader self");
    add("ruby", "control", "end do elsif unless begin ensure rescue require");
    add("sh", "control",
        "if then else elif fi for in do done while case esac until");
    add("sh", "keyword", "export function local readonly declare set unset");
    add("lua", "control", "then elseif end do repeat until in");
    add("powershell perl php r", "keyword",
        "function foreach param class my sub use");
    add("sql", "keyword",
        "select insert update delete from into values set create alter drop "
        "table "
        "as where join left right inner outer on order group by limit offset "
        "having union all distinct not and or in is asc desc with primary key");
    add("dockerfile", "keyword",
        "from run copy workdir arg env cmd entrypoint as add expose user");
    add("cmake", "control",
        "if elseif else endif foreach endforeach function endfunction");
    add("asm", "keyword", "section global extern align byte word dword qword");
    add("rust go", "type",
        "bool string str usize isize i8 i16 i32 i64 u8 u16 u32 u64 f32 f64");
    add("json jsonc yaml toml ini javascript typescript qml java csharp swift "
        "kotlin dart rust go ruby sql php generic",
        "constant", "true false null");
    add("go lua ruby swift", "constant", "nil");
    add("python", "constant", "True False None");
    return words;
  }();
  static const Vocabulary empty;
  const auto it = languages.constFind(id);
  return it == languages.cend() ? empty : it.value();
}

qsizetype skipSpace(QStringView line, qsizetype pos) {
  while (pos < line.size() && line[pos].isSpace())
    ++pos;
  return pos;
}

bool digitInBase(QChar c, int base) {
  const auto digit = c.digitValue();
  return (digit >= 0 && digit < base) ||
         (base == 16 && c.toLower() >= 'a' && c.toLower() <= 'f');
}

// Match a number from its first digit (or decimal point). Revalidating a
// whole minified JSON line at every number makes a long array quadratic.
qsizetype numberEnd(QStringView rest, bool apostrophes) {
  qsizetype i = 0;
  const auto digits = [&](int base) {
    while (i < rest.size()) {
      const auto c = rest[i];
      if (!digitInBase(c, base) && c != '_' &&
          !(apostrophes && c == '\'' && i && i + 1 < rest.size() &&
            digitInBase(rest[i - 1], base) && digitInBase(rest[i + 1], base)))
        break;
      ++i;
    }
  };
  if (rest.size() > 2 && rest.front() == '0') {
    const auto prefix = rest[1].toLower();
    const int base = prefix == 'x'   ? 16
                     : prefix == 'b' ? 2
                     : prefix == 'o' ? 8
                                     : 0;
    if (base) {
      i = 2;
      digits(base);
    }
  }
  if (!i) {
    digits(10);
    if (i < rest.size() && rest[i] == '.' &&
        !rest.sliced(i).startsWith(u"..")) {
      ++i;
      digits(10);
    }
    if (i < rest.size() && rest[i].toLower() == 'e') {
      const auto exponent = i++;
      if (i < rest.size() && (rest[i] == '+' || rest[i] == '-'))
        ++i;
      if (i < rest.size() && rest[i].isDigit())
        digits(10);
      else
        i = exponent;
    }
  }
  const auto suffix = i;
  while (i < rest.size() && QStringView(u"uUlLfFnN").contains(rest[i]))
    ++i;
  return i < rest.size() && rest[i].isLetterOrNumber() ? suffix : i;
}

// Return the start of the payload, or zero for an ordinary identifier.
// Raw strings can span blocks and have a per-literal closing delimiter.
qsizetype beginRaw(QStringView tail, QStringView word, const QString &id,
                   State &state) {
  if ((id == "cpp" || id == "objc") && tail.startsWith('"') &&
      (word == u"R" || word == u"u8R" || word == u"uR" || word == u"UR" ||
       word == u"LR")) {
    const auto tag = tail.sliced(1).left(17);
    const auto open = tag.indexOf('(');
    if (open >= 0) {
      state.End = ')' + tag.first(open).toString() + '"';
      return open + 2;
    }
  } else if (id == "rust" && (word == u"r" || word == u"br")) {
    qsizetype hashes = 0;
    while (hashes < tail.size() && tail[hashes] == '#')
      ++hashes;
    if (hashes < tail.size() && tail[hashes] == '"') {
      state.End = '"' + tail.first(hashes).toString();
      return hashes + 1;
    }
  }
  return 0;
}

// One pass through a literal or comment. Ignore escaped closing quotes
// without mistaking a quote after an escaped backslash for an escape.
qsizetype finish(QStringView line, qsizetype pos, State &state) {
  while (pos < line.size()) {
    if (line.sliced(pos).startsWith(state.End)) {
      pos += state.End.size();
      state.End.clear();
      break;
    }
    if (!state.Comment && !state.Raw && line[pos] == '\\' &&
        pos + 1 < line.size())
      ++pos;
    ++pos;
  }
  return pos;
}

// Only HTML enters a nested language. A raw-text end tag belongs to HTML
// even when the script or stylesheet ends with an unfinished literal.
qsizetype embeddedEnd(QStringView line, qsizetype pos, bool style) {
  const auto tag = style ? QStringView(u"</style") : QStringView(u"</script");
  while ((pos = line.indexOf(tag, pos, Qt::CaseInsensitive)) >= 0) {
    const auto after = pos + tag.size();
    if (after == line.size() || line[after].isSpace() || line[after] == '>' ||
        line[after] == '/')
      return pos;
    pos = after;
  }
  return line.size();
}

template <typename Painter>
void highlightRange(Painter &apply, qsizetype offset, QStringView line,
                    const QString &id, const QVariantMap &palette,
                    State &state) {
  const auto size = line.size();
  const auto paint = [&](qsizetype start, qsizetype end, const QString &role) {
    if (role.isEmpty() || start == end)
      return;
    auto color = palette.value(role).value<QColor>();
    if (!color.isValid() &&
        (role == "control" || role == "type" || role == "constant"))
      color = palette.value("keyword").value<QColor>();
    if (!color.isValid())
      return;
    apply(offset + start, end - start, color);
  };

  if (id == "diff") {
    if (line.startsWith(u"@@") || line.startsWith(u"diff ") ||
        line.startsWith(u"--- ") || line.startsWith(u"+++ "))
      paint(0, size, "keyword");
    else if (line.startsWith('+') || line.startsWith('-'))
      paint(0, size, line.startsWith('+') ? "added" : "removed");
    return;
  }

  const auto &words = wordsFor(id);
  const bool markup = id == "html" || id == "xml";
  const bool config = id == "yaml" || id == "toml" || id == "ini";
  const bool js = id == "javascript" || id == "typescript" || id == "qml";
  const bool hash = config || id == "python" || id == "sh" || id == "ruby" ||
                    id == "cmake" || id == "powershell" || id == "make" ||
                    id == "r" || id == "perl" || id == "dockerfile";
  const bool slash =
      !hash && !markup && id != "json" && id != "lua" && id != "sql";
  const bool fold = id == "sql" || id == "asm" || id == "dockerfile" ||
                    id == "powershell" || id == "cmake";
  const auto first = skipSpace(line, 0);
  for (qsizetype pos = 0; pos < size;) {
    const auto begin = pos;
    if (id == "html" && !state.InTag && !state.Embedded.isEmpty()) {
      pos = embeddedEnd(line, pos, state.Embedded == "css");
      if (pos != begin)
        highlightRange(apply, offset + begin, line.sliced(begin, pos - begin),
                       state.Embedded, palette, state);
      if (pos == size)
        return;
      state = {};
      // Process the closing HTML tag on the next pass.
      continue;
    }
    if (!state.End.isEmpty()) {
      pos = finish(line, pos, state);
      paint(begin, pos, state.Comment ? "comment" : "string");
      continue;
    }
    const auto rest = line.sliced(pos);
    const auto ch = rest.front();
    if (ch.isSpace()) {
      ++pos;
      continue;
    }
    // Lua long strings and comments use matching levels: [=[...]=],
    // [==[...]==], etc. A shorter closing bracket is part of the text.
    if (id == "lua" && (ch == '[' || rest.startsWith(u"--["))) {
      const auto open = ch == '[' ? 0 : 2;
      auto end = open + 1;
      while (end < rest.size() && rest[end] == '=')
        ++end;
      if (end < rest.size() && rest[end] == '[') {
        state.Comment = open != 0;
        state.Raw = true;
        state.End =
            ']' + rest.sliced(open + 1, end - open - 1).toString() + ']';
        pos = finish(line, pos + end + 1, state);
        paint(begin, pos, state.Comment ? "comment" : "string");
        continue;
      }
    }
    if ((markup && rest.startsWith(u"<!--")) ||
        ((slash || id == "sql") && rest.startsWith(u"/*")) ||
        (id == "powershell" && rest.startsWith(u"<#"))) {
      state.Comment = true;
      state.End = markup ? "-->" : id == "powershell" ? "#>" : "*/";
      pos = finish(line, pos + (markup ? 4 : 2), state);
      paint(begin, pos, "comment");
      continue;
    }
    if (markup) {
      if (ch == '<') {
        state.InTag = true;
        ++pos;
        if (pos < size &&
            (line[pos] == '/' || line[pos] == '?' || line[pos] == '!'))
          ++pos;
        while (pos < size && !line[pos].isSpace() && line[pos] != '>' &&
               line[pos] != '/')
          ++pos;
        if (id == "html") {
          const auto tag = line.sliced(begin, pos - begin);
          if (tag.compare(u"<script", Qt::CaseInsensitive) == 0)
            state.Embedded = "javascript";
          else if (tag.compare(u"<style", Qt::CaseInsensitive) == 0)
            state.Embedded = "css";
        }
        paint(begin, pos, "keyword");
        continue;
      }
      if (ch == '>') {
        state.InTag = false;
        if (pos && line[pos - 1] == '/')
          state.Embedded.clear();
      }
      if (!state.InTag) {
        ++pos;
        continue;
      }
    }
    if ((ch == '#' && (hash || id == "generic" || id == "php" ||
                       (pos == 0 && rest.startsWith(u"#!")))) ||
        (ch == ';' && (id == "ini" || id == "asm")) ||
        ((id == "lua" || id == "sql") && rest.startsWith(u"--")) ||
        (slash && id != "css" && rest.startsWith(u"//"))) {
      paint(pos, size, "comment");
      break;
    }
    if ((config || id == "sh") && ch == '\'' && pos > 0 &&
        line[pos - 1].isLetter()) {
      ++pos;
      continue;
    }
    // A Rust lifetime such as 'a is not the start of a character.
    if (id == "rust" && ch == '\'' && rest.size() > 1 &&
        (rest[1].isLetter() || rest[1] == '_') &&
        (rest.size() < 3 || rest[2] != '\'')) {
      ++pos;
      continue;
    }
    const bool backtick =
        ch == '`' && (js || id == "go" || id == "sh" || id == "sql");
    if (ch == '"' || ch == '\'' || backtick) {
      const bool triple =
          (id == "python" || id == "toml" || id == "kotlin" || id == "swift" ||
           id == "java" || id == "dart" || id == "csharp" || id == "generic") &&
          rest.size() >= 3 && rest[1] == ch && rest[2] == ch;
      state.Comment = false;
      state.Raw = backtick && id == "go";
      state.End = QString(triple ? 3 : 1, ch);
      pos = finish(line, pos + state.End.size(), state);
      const auto next = skipSpace(line, pos);
      const bool key = (id == "json" || id == "jsonc" || js || config) &&
                       next < size && line[next] == ':';
      paint(begin, pos, key ? "variable" : "string");
      if (!triple && !backtick && !markup && id != "sh" && id != "sql")
        state.End.clear();
      continue;
    }
    if (id == "css" && ch == '#') {
      ++pos;
      while (pos < size && digitInBase(line[pos], 16))
        ++pos;
      const auto digits = pos - begin - 1;
      if ((digits == 3 || digits == 4 || digits == 6 || digits == 8) &&
          (pos == size || !line[pos].isLetterOrNumber()))
        paint(begin, pos, "number");
      continue;
    }
    if (ch.isDigit() || (ch == '.' && rest.size() > 1 && rest[1].isDigit())) {
      pos += numberEnd(rest, id == "cpp" || id == "objc" || id == "c");
      paint(begin, pos, "number");
      continue;
    }
    if (ch == '#' && pos == first &&
        (id == "c" || id == "cpp" || id == "objc")) {
      const auto name = skipSpace(line, pos + 1);
      pos = name;
      while (pos < size && line[pos].isLetter())
        ++pos;
      paint(begin, pos, "control");
      const auto directive = line.sliced(name, pos - name);
      if (directive == u"include" || directive == u"import") {
        const auto start = skipSpace(line, pos);
        if (start < size && line[start] == '<') {
          const auto end = line.indexOf('>', start);
          if (end >= 0) {
            paint(start, end + 1, "string");
            pos = end + 1;
          }
        }
      }
      continue;
    }
    if (!ch.isLetter() && ch != '_' && ch != '$') {
      ++pos;
      continue;
    }
    ++pos;
    while (pos < size &&
           (line[pos].isLetterOrNumber() || line[pos] == '_' ||
            ((config || markup || id == "css") && line[pos] == '-')))
      ++pos;
    const auto word = line.sliced(begin, pos - begin).toString();
    if (const auto open = beginRaw(line.sliced(pos), word, id, state)) {
      state.Raw = true;
      state.Comment = false;
      pos = finish(line, pos + open, state);
      paint(begin, pos, "string");
      continue;
    }
    const auto next = skipSpace(line, pos);
    const auto after = next == size ? QChar() : line[next];
    if (markup && state.Embedded == "javascript" && after == '=' &&
        word.compare("lang", Qt::CaseInsensitive) == 0) {
      const auto value = line.sliced(skipSpace(line, next + 1));
      if (value.startsWith(u"\"ts\"") || value.startsWith(u"'ts'"))
        state.Embedded = "typescript";
    }
    auto role = words.value(fold ? word.toLower() : word);
    if (markup || (config && (after == ':' || after == '=')) ||
        (after == ':' && (id == "css" || id == "qml")))
      role = "variable";
    else if (id == "python" && (after == '"' || after == '\'') && pos == next &&
             word.size() <= 2 &&
             QString("r b f u rf fr rb br").split(' ').contains(word.toLower()))
      role = "string";
    else if (role.isEmpty() &&
             (after == '(' || (begin && line[begin - 1] == '@')))
      role = "function";
    else if (role.isEmpty() && id == "asm" && begin == first)
      role = after == ':' ? "function" : "keyword";
    else if (role.isEmpty() && !config && id != "generic" && !fold) {
      if (word.size() > 1 && word.isUpper())
        role = "constant";
      else if (ch.isUpper())
        role = "type";
      else if (ch == '$' || js || id == "python" || after == '=')
        role = "variable";
    }
    paint(begin, pos, role);
  }
}
} // namespace

void highlight(const QTextBlock &block, const QString &id,
               const QVariantMap &palette, State &state) {
  if (palette.isEmpty() || id.isEmpty() || id == "plain" || id == "markdown")
    return;
  const auto text = block.text();
  QTextCursor cursor(block);
  const auto apply = [&](int start, int length, const QColor &color) {
    QTextCharFormat ink;
    ink.setForeground(color);
    cursor.setPosition(start);
    cursor.setPosition(start + length, QTextCursor::KeepAnchor);
    cursor.mergeCharFormat(ink);
  };
  highlightRange(apply, block.position(), text, id, palette, state);
}

void EditorHighlighter::setStyle(const QString &language,
                                 const QVariantMap &palette) {
  if (language == Language && Palette == palette)
    return;
  Language = language;
  Palette = palette;
  rehighlight();
}

void EditorHighlighter::highlightBlock(const QString &text) {
  struct Continuation final : QTextBlockUserData {
    State Next;
  };
  State state;
  if (auto *prev =
          dynamic_cast<Continuation *>(currentBlock().previous().userData()))
    state = prev->Next;
  const auto apply = [this](int start, int length, const QColor &color) {
    setFormat(start, length, color);
  };
  if (!Palette.isEmpty() && !Language.isEmpty() && Language != "plain")
    highlightRange(apply, 0, text, Language, Palette, state);

  // Qt carries only an integer between blocks. Preserve the actual closing
  // delimiter, embedded language etc. and propagate only a changed state.
  auto *old = dynamic_cast<Continuation *>(currentBlockUserData());
  if (state == (old ? old->Next : State{}))
    return;
  if (state == State{}) {
    setCurrentBlockUserData(nullptr);
    setCurrentBlockState(-1);
  } else {
    auto *next = new Continuation;
    next->Next = std::move(state);
    setCurrentBlockUserData(next);
    setCurrentBlockState(currentBlockState() == 1 ? 0 : 1);
  }
}

} // namespace neverd::harness::syntax
