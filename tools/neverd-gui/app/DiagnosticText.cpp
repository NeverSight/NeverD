//===- DiagnosticText.cpp - Localized worker messages ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep raw diagnostics available to the protocol and localize their display.
//===----------------------------------------------------------------------===//
#include "DiagnosticText.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <algorithm>
#include <initializer_list>
#include <iterator>

namespace neverd::gui {
namespace {
// The worker speaks English independently of the UI language. Match only
// whole diagnostics, not arbitrary text containing one of these phrases.
#include "PatchDiagnostics.def"
#include "WorkerDiagnostics.def"

// Only substitute the single slot after matching both ends of the
// English template. A name can contain '%' or even another diagnostic.
// Address and limit templates accept only their original numeric syntax.
QString withArgument(const QString &message, const char *context,
                     std::initializer_list<const char *> keys,
                     const QRegularExpression *pattern = nullptr) {
  for (const auto *key : keys) {
    const auto text = QLatin1StringView(key);
    const auto slot = text.indexOf(QLatin1StringView("%1"));
    const auto prefix = text.first(slot);
    const auto suffix = text.sliced(slot + 2);
    if (message.size() <= prefix.size() + suffix.size() ||
        !message.startsWith(prefix) || !message.endsWith(suffix))
      continue;
    const auto argument = message.sliced(
        prefix.size(), message.size() - prefix.size() - suffix.size());
    if (!pattern || pattern->match(argument).hasMatch())
      return QCoreApplication::translate(context, key).arg(argument);
  }
  return {};
}

const QRegularExpression &decimal() {
  static const QRegularExpression digits(QStringLiteral(R"(\A[0-9]+\z)"));
  return digits;
}

QString operandDiagnostic(const QString &message) {
  static constexpr const char *keys[] = {
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "This engine keeps no operand formats"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "Save or reload staged annotations before formatting an operand"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "Operand types are shown for x86, ARM, AArch64, SBF "
                        "and EVM instructions only"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "This engine shows no structure offsets of local types"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "A structure offset has no sign or bits of its own to change"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "Only a structure offset goes to other instructions"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "Select an actual decoded immediate operand"),
      QT_TRANSLATE_NOOP("OperandDiagnostic", "an operand index is 0 to 7"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "An enum operand requires a type and optional flags mode"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "only an enum operand has a flags mode"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "only a structure offset names a type and a delta"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "a structure offset names its local type, an integer "
                        "delta, and neither negates nor inverts"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "This engine cannot fit local types to code"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "accesses must be a list of at most 4096 accesses"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "A fit follows an instruction's pointer or a parameter, not both"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "the parameter does not arrive in an integer register, "
                        "where NeverD follows a pointer's accesses"),
      QT_TRANSLATE_NOOP("OperandDiagnostic", "the function's analysis failed"),
      QT_TRANSLATE_NOOP("OperandDiagnostic", "delta must be an integer"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "also lists instruction addresses"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "an operand format is a JSON object"),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "an operand's base is number, hex, decimal, binary, "
                        "char, offset, struct or enum"),
      QT_TRANSLATE_NOOP(
          "OperandDiagnostic",
          "action is a base of OperandFormats.def, \"negate\" or \"invert\""),
      QT_TRANSLATE_NOOP("OperandDiagnostic",
                        "The value is outside the operand's logical width"),
  };
  for (const auto *key : keys)
    if (message == QLatin1String(key))
      return QCoreApplication::translate("OperandDiagnostic", key);

  static const QRegularExpression address(
      QStringLiteral(R"(\A0x[0-9a-fA-F]+\z)"));
  const auto at = withArgument(
      message, "OperandDiagnostic",
      {QT_TRANSLATE_NOOP("OperandDiagnostic", "No instruction starts at %1"),
       QT_TRANSLATE_NOOP("OperandDiagnostic",
                         "The instruction at %1 has no number or displacement "
                         "from a register to show as a structure offset"),
       QT_TRANSLATE_NOOP("OperandDiagnostic",
                         "The instruction at %1 has no number to format"),
       QT_TRANSLATE_NOOP("OperandDiagnostic", "%1 is not in the image"),
       QT_TRANSLATE_NOOP("OperandDiagnostic", "%1 is not in executable code"),
       QT_TRANSLATE_NOOP("OperandDiagnostic", "no function starts at %1"),
       QT_TRANSLATE_NOOP(
           "OperandDiagnostic",
           "the instruction at %1 reaches no memory through a pointer")},
      &address);
  if (!at.isNull())
    return at;
  const auto count = withArgument(
      message, "OperandDiagnostic",
      {QT_TRANSLATE_NOOP("OperandDiagnostic",
                         "also lists at most %1 instructions"),
       QT_TRANSLATE_NOOP(
           "OperandDiagnostic",
           "An enumerator names at most 64 bits; this PUSH carries %1")},
      &decimal());
  if (!count.isNull())
    return count;
  return withArgument(message, "OperandDiagnostic",
                      {QT_TRANSLATE_NOOP("OperandDiagnostic",
                                         "no structure or union named %1")});
}

QString translated(const char *key) {
  return QCoreApplication::translate("PatchDiagnostic", key);
}

QString fieldName(const QString &field) {
  for (const auto *key :
       {QT_TRANSLATE_NOOP("PatchDiagnostic", "a code pointer relocation"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "a data pointer relocation"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "a relative code relocation"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "a relative data relocation"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "an authenticated pointer fixup"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "a base relocation"),
        QT_TRANSLATE_NOOP("PatchDiagnostic", "a relocation")})
    if (field == QLatin1String(key))
      return translated(key);
  return withArgument(
      field, "PatchDiagnostic",
      {QT_TRANSLATE_NOOP("PatchDiagnostic", "the import slot of %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "the bind slot of %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "a relocation against %1")});
}

QString overlayMessage(const QString &message) {
  for (const auto *key : kPatchMessages)
    if (message == QLatin1String(key))
      return translated(key);

  const auto limit = withArgument(
      message, "PatchDiagnostic",
      {QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "a patch changes at most %1 bytes at once"),
       QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "a project holds at most %1 patched bytes"),
       QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "a project holds at most %1 separate patches"),
       QT_TRANSLATE_NOOP(
           "PatchDiagnostic",
           "source input must contain between 1 byte and %1 MiB")},
      &decimal());
  if (!limit.isNull())
    return limit;

  static const QRegularExpression noSegment(
      QStringLiteral(R"(\A(0x[0-9a-fA-F]+) is in no segment of the image\z)"));
  if (const auto m = noSegment.match(message); m.hasMatch()) {
    return translated(QT_TRANSLATE_NOOP("PatchDiagnostic",
                                        "%1 is in no segment of the image"))
        .arg(m.captured(1));
  }

  static const QRegularExpression noPatch(
      QStringLiteral(R"(\Anothing is patched at (0x[0-9a-fA-F]+)\z)"));
  if (const auto m = noPatch.match(message); m.hasMatch()) {
    return translated(
               QT_TRANSLATE_NOOP("PatchDiagnostic", "nothing is patched at %1"))
        .arg(m.captured(1));
  }

  static const QRegularExpression emptyRange(QStringLiteral(
      R"(\Anothing is patched in (0x[0-9a-fA-F]+)\.\.\+([0-9]+)\z)"));
  if (const auto m = emptyRange.match(message); m.hasMatch()) {
    return translated(QT_TRANSLATE_NOOP("PatchDiagnostic",
                                        "nothing is patched in %1..+%2"))
        .arg(m.captured(1), m.captured(2));
  }

  static const QRegularExpression pastFile(QStringLiteral(
      R"(\Athe input file holds ([0-9]+) bytes; it has no bytes (0x[0-9a-fA-F]+)\.\.\+([0-9]+)\z)"));
  if (const auto m = pastFile.match(message); m.hasMatch()) {
    return translated(
               QT_TRANSLATE_NOOP(
                   "PatchDiagnostic",
                   "the input file holds %1 bytes; it has no bytes %2..+%3"))
        .arg(m.captured(1), m.captured(2), m.captured(3));
  }

  static const QRegularExpression noFileBytes(QStringLiteral(
      R"(\A(0x[0-9a-fA-F]+)\.\.\+([0-9]+) has no file bytes: (.+) holds ([0-9]+) bytes of the file from (0x[0-9a-fA-F]+), and memory the loader zero-fills has no input byte to patch\z)"));
  if (const auto m = noFileBytes.match(message); m.hasMatch()) {
    const auto segment = m.captured(3);
    return translated(
               QT_TRANSLATE_NOOP("PatchDiagnostic",
                                 "%1..+%2 has no file bytes: %3 holds %4 bytes "
                                 "of the file from %5, and memory the loader "
                                 "zero-fills has no input byte to patch"))
        .arg(m.captured(1), m.captured(2),
             segment == "its segment" ? translated(QT_TRANSLATE_NOOP(
                                            "PatchDiagnostic", "its segment"))
                                      : segment,
             m.captured(4), m.captured(5));
  }

  static const QRegularExpression relocation(QStringLiteral(
      R"(\A(.+) at (0x[0-9a-fA-F]+) reaches into the patch; the loader writes that field when it loads the image, over any patch\z)"));
  if (const auto m = relocation.match(message); m.hasMatch()) {
    const auto name = fieldName(m.captured(1));
    if (!name.isNull())
      return translated(
                 QT_TRANSLATE_NOOP(
                     "PatchDiagnostic",
                     "%1 at %2 reaches into the patch; the loader writes that "
                     "field when it loads the image, over any patch"))
          .arg(name, m.captured(2));
  }

  static const QRegularExpression mismatch(QStringLiteral(
      R"(\Athe image's byte at (0x[0-9a-fA-F]+) \(((?:0x)?[0-9a-fA-F]{2})\) is not the input file's \(((?:0x)?[0-9a-fA-F]{2}) at file offset (0x[0-9a-fA-F]+)\): the loader rewrote it, as relocations do, so no input byte remains to restore\z)"));
  if (const auto m = mismatch.match(message); m.hasMatch()) {
    return translated(
               QT_TRANSLATE_NOOP(
                   "PatchDiagnostic",
                   "the image's byte at %1 (%2) is not the input file's (%3 at "
                   "file offset %4): the loader rewrote it, as relocations do, "
                   "so no input byte remains to restore"))
        .arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4));
  }

  static const QRegularExpression offset(QStringLiteral(
      R"(\Athe row's address maps to file offset (0x[0-9a-fA-F]+), not (0x[0-9a-fA-F]+): the patches describe another build or slice of the input\z)"));
  if (const auto m = offset.match(message); m.hasMatch()) {
    return translated(
               QT_TRANSLATE_NOOP(
                   "PatchDiagnostic",
                   "the row's address maps to file offset %1, not %2: the "
                   "patches describe another build or slice of the input"))
        .arg(m.captured(1), m.captured(2));
  }
  return {};
}

QString patchText(const QString &message) {
  if (auto text = overlayMessage(message); !text.isNull())
    return text;

  // The overlay can qualify a refusal with the exact record address. Leave
  // the entire message untouched if the refusal itself is unknown.
  static const QRegularExpression row(
      QStringLiteral(R"(\A(.+) \(row at (0x[0-9a-fA-F]+)\)\z)"));
  if (const auto m = row.match(message); m.hasMatch()) {
    const auto reason = overlayMessage(m.captured(1));
    if (!reason.isNull())
      return translated(QT_TRANSLATE_NOOP("PatchDiagnostic", "%1 (row at %2)"))
          .arg(reason, m.captured(2));
  }

  // The compiler owns all output after the process status, including newlines.
  static const QRegularExpression process(
      QStringLiteral(R"(\Aprocess failed \((-?[0-9]+)\): ([\s\S]*)\z)"));
  if (const auto m = process.match(message); m.hasMatch())
    return translated(
               QT_TRANSLATE_NOOP("PatchDiagnostic", "process failed (%1): %2"))
        .arg(m.captured(1), m.captured(2));

  return withArgument(
      message, "PatchDiagnostic",
      {QT_TRANSLATE_NOOP("PatchDiagnostic", "cannot read the input file %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "byte patch snapshot failed: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "byte patch range snapshot failed: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "project writer unavailable: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "source patch failed: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "cannot reset diagnostic file: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "missing value after %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "unsupported source option: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "selected executable not found: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic",
                         "cannot create temporary directory: %1"),
       QT_TRANSLATE_NOOP("PatchDiagnostic", "cannot write source: %1")});
}
} // namespace

QString workerDiagnostic(const QString &message) {
  const auto key =
      std::lower_bound(std::begin(kWorkerMessages), std::end(kWorkerMessages),
                       message, [](const char *candidate, const QString &text) {
                         return QLatin1String(candidate) < text;
                       });
  if (key != std::end(kWorkerMessages) && message == QLatin1String(*key))
    return QCoreApplication::translate("QueryDiagnostic", *key);
  const auto size = withArgument(
      message, "QueryDiagnostic",
      {QT_TRANSLATE_NOOP("QueryDiagnostic",
                         "min_length must be an integer from 1 to %1")},
      &decimal());
  if (!size.isNull())
    return size;
  const auto text = withArgument(
      message, "QueryDiagnostic",
      {QT_TRANSLATE_NOOP("QueryDiagnostic", "Unknown text encoding: %1"),
       QT_TRANSLATE_NOOP("QueryDiagnostic", "Unknown string encoding: %1"),
       QT_TRANSLATE_NOOP("QueryDiagnostic", "Unknown worker operation: %1")});
  return text.isNull() ? message : text;
}

QString workerFailureText(const QJsonObject &reply, const QString &fallback) {
  const auto message = reply.value("error").toObject().value("message");
  return message.isString() ? workerDiagnostic(message.toString()) : fallback;
}

QString patchDiagnostic(const QString &message) {
  if (message.startsWith(QLatin1String("source compiler: "))) {
    const auto detail =
        message.sliced(QLatin1StringView("source compiler: ").size());
    const auto text = patchText(detail);
    return translated(
               QT_TRANSLATE_NOOP("PatchDiagnostic", "source compiler: %1"))
        .arg(text.isNull() ? detail : text);
  }
  const auto text = patchText(message);
  return text.isNull() ? workerDiagnostic(message) : text;
}

QString workerDiagnostic(const QString &operation, const QString &message) {
  if (operation.startsWith(QLatin1String("patch_")) || operation == "patches" ||
      operation == "source_patch" || operation == "source_patch_context")
    return patchDiagnostic(message);
  if (operation == "operand_format" || operation == "local_types_fit") {
    const auto text = operandDiagnostic(message);
    if (!text.isNull())
      return text;
  }
  return workerDiagnostic(message);
}
} // namespace neverd::gui
