//===- X87CapabilitiesModel.cpp - Shared x87 inventory view
//----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Joins instruction forms to the report's explicit coverage dimensions.
//===----------------------------------------------------------------------===//

#include "X87CapabilitiesModel.h"

#include <QJsonDocument>
#include <QSet>

namespace neverd::gui {
namespace {
const QStringList CoverageDimensions{"coverage_class", "source_mode",
                                     "state_path",     "consumer",
                                     "backend",        "destination"};
const QStringList SourceDimensions{"source_mode", "abi", "state_path"};

bool strings(const QJsonObject &Object, const QStringList &Keys) {
  for (const auto &Key : Keys)
    if (!Object.value(Key).isString() || Object.value(Key).toString().isEmpty())
      return false;
  return true;
}
bool unique(const QJsonObject &Object, const QStringList &Keys,
            QSet<QByteArray> &Seen) {
  QJsonArray Key;
  for (const auto &Name : Keys)
    Key.append(Object.value(Name));
  const auto Bytes = QJsonDocument(Key).toJson(QJsonDocument::Compact);
  if (Seen.contains(Bytes))
    return false;
  Seen.insert(Bytes);
  return true;
}
bool matches(const QJsonObject &Cell, const QJsonObject &Dimensions,
             const QStringList &Keys) {
  for (const auto &Key : Keys)
    if (Key != QLatin1String("coverage_class") &&
        Cell.value(Key) != Dimensions.value(Key))
      return false;
  return true;
}
} // namespace

X87CapabilitiesModel::X87CapabilitiesModel(QObject *Parent)
    : QAbstractTableModel(Parent) {}

QString X87CapabilitiesModel::incompatibleReport() {
  return tr("The engine returned an incompatible x87 capability report.");
}

void X87CapabilitiesModel::retranslate() {
  emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
  if (rowCount())
    emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
}

// Display the precise report text for this version of the provider. An
// unfamiliar code or a changed qualification must be shown verbatim.
QString X87CapabilitiesModel::reportText(const QString &Raw) {
  static constexpr const char *Keys[] = {
      QT_TR_NOOP("supported-exact"),
      QT_TR_NOOP("explicitly-approximate"),
      QT_TR_NOOP("conservative-unknown"),
      QT_TR_NOOP("unsupported"),
      QT_TR_NOOP("unqualified"),
      QT_TR_NOOP("typed-stack"),
      QT_TR_NOOP("owned-context"),
      QT_TR_NOOP("lift"),
      QT_TR_NOOP("ir-analysis"),
      QT_TR_NOOP("concrete"),
      QT_TR_NOOP("symbolic"),
      QT_TR_NOOP("checked-refinement"),
      QT_TR_NOOP("translation"),
      QT_TR_NOOP("native-x86"),
      QT_TR_NOOP("portable"),
      QT_TR_NOOP("native-reference"),
      QT_TR_NOOP("invalid-query-dimension"),
      QT_TR_NOOP("unsupported-or-malformed-encoding"),
      QT_TR_NOOP("owned-context-requires-x86-64-source"),
      QT_TR_NOOP("instruction-refused-by-typed-stack"),
      QT_TR_NOOP("portable-translation-requires-owned-x64-state"),
      QT_TR_NOOP("translation-requires-explicit-portable-runtime"),
      QT_TR_NOOP("portable-translation-requires-linux-aarch64"),
      QT_TR_NOOP("instruction-outside-portable-runtime-profile"),
      QT_TR_NOOP(
          "explicit-portable-x87-translation-v1; excluded-effects-refuse"),
      QT_TR_NOOP("analysis-requires-backend-none"),
      QT_TR_NOOP("complete-x87-formal-model-unqualified"),
      QT_TR_NOOP("representation-does-not-qualify-execution"),
      QT_TR_NOOP("typed-concrete-uses-value-projection"),
      QT_TR_NOOP("typed-concrete-complete-instruction-unqualified"),
      QT_TR_NOOP("instruction-outside-portable-profile"),
      QT_TR_NOOP("portable-32-bit-host-unqualified"),
      QT_TR_NOOP(
          "admitted-portable-instruction-slice; excluded-effects-refuse"),
      QT_TR_NOOP("concrete-backend-required"),
      QT_TR_NOOP("native-context-requires-x86-64-host"),
      QT_TR_NOOP("processor-dependent-operation-requires-native-reference"),
      QT_TR_NOOP("native-result-is-not-portable-or-formal-evidence"),
      QT_TR_NOOP("portable-generated-requires-owned-x64-state"),
      QT_TR_NOOP(
          "explicit-portable-generated-interface; ordinary-emission-unchanged"),
      QT_TR_NOOP("generated-x87-runtime-unqualified"),
      QT_TR_NOOP("destination-lacks-qualified-x87-runtime"),
      QT_TR_NOOP("emission-does-not-qualify-complete-state-or-exceptions"),
      QT_TR_NOOP("invalid-query"),
      QT_TR_NOOP("none"),
      QT_TR_NOOP("explicit incoming state; validated encoding, memory and "
                 "CFG/call contract"),
      QT_TR_NOOP(
          "explicit C++ TranslationRuntimeProfileV1::PortableX87; native Linux "
          "AArch64 ELF; x64 owned state with authenticated "
          "neverd.x87.portable-v1 extension; version-matched runtime; checked "
          "object/registry/credential binding; exact-span memory; raw "
          "transport preserves encodings; RejectExecutableWrites or "
          "InvalidateOnExecutableWrite; RejectExecutableWrites requires no "
          "writable executable mappings; masked finite instruction domain; no "
          "integer-flag x87 forms, floating call ABI, MMX data operations or "
          "general environment operations; FNOP/EMMS/FEMMS retain their state "
          "effects; legacy C/Python/CLI translation object interfaces remain "
          "scalar-only"),
      QT_TR_NOOP("explicit setX87PortableMode(true); x64 owned state; known "
                 "CW/SW and read payloads; authenticated ordinary memory; no "
                 "pending waiting exception or stack fault; data instructions "
                 "require all exception masks; FLDCW admits only all-masked "
                 "input; arithmetic/comparisons/integer stores require "
                 "canonical finite operands; raw m80/register moves retain "
                 "encodings; FNOP retains undefined condition codes, EMMS "
                 "preserves payload provenance and FEMMS invalidates it; "
                 "undefined C0/C2/C3/FOP/register FDP are not CPU identity"),
      QT_TR_NOOP(
          "x86-64 GCC/Clang; FXSAVE/FXRSTOR; SSE3 for FISTTP; known CW/SW, "
          "tags and demanded payloads; valid PC/RC; no pending unmasked "
          "exception at waiting boundaries; authenticated ordinary memory; "
          "FBLD requires decimal digits 0-9 (undefined digits are not "
          "native-reference inputs); processor-dependent operations require "
          "explicit non-strict native-reference mode"),
      QT_TR_NOOP(
          "explicit C++ preparePortableX87Function/emitPortableX87; Linux "
          "little-endian x64/AArch64, LLVM/Clang 23; recovered x64 owned "
          "integer ABI with numeric guest arguments, explicit context and "
          "source-result pointer, uint32 status return; version-matched "
          "neverd_x87_runtime; authenticated state and exact-span memory; "
          "masked finite instruction domain; raw transport preserves "
          "encodings; no integer-flag x87 forms, floating/call ABI, ordinary "
          "guest memory operations, MMX data operations or general environment "
          "handoffs; FNOP/EMMS/FEMMS retain their state effects; failure "
          "preserves completed prefix and leaves source result unpublished"),
      QT_TR_NOOP(
          "x86 GCC/Clang GNU assembly and target x87; actual source/target ABI "
          "and long-double layout; FBLD numerical scope requires decimal "
          "digits 0-9; typed BCD guards require valid CW and all exception "
          "masks; out-of-scope typed BCD inputs trap before conversion; typed "
          "FPTAN/FSINCOS/FXTRACT pairs require proved source/destination tags, "
          "canonical finite input and valid all-masked CW; FPTAN/FSINCOS "
          "require abs(input) < 2^63; other pair inputs trap before execution; "
          "HighC sampled-status helpers require initialized TLS; typed C value "
          "operations require 64-bit significand long double; admitted "
          "CFG/tag/control and call preconditions"),
      QT_TR_NOOP(
          "join forms.coverage_class with coverage; source_paths records "
          "actual ABI contracts; explicit state-path coverage is "
          "ABI-independent; all unlisted dimensions/encodings are unsupported"),
      QT_TR_NOOP("exact-only by default; native-reference approximation never "
                 "supplies exact or checked-equivalence evidence"),
      QT_TR_NOOP("test_sources are regression source references, not passing "
                 "results, CPU qualifications or reusable proof receipts"),
      QT_TR_NOOP("binary80; ABI-specific padding"),
      QT_TR_NOOP("private stack; external state export/refresh required; "
                 "override cannot qualify an x87 return ABI"),
      QT_TR_NOOP("typed stack; independently prove parameters, ST0 results and "
                 "stack effects; ABI does not authenticate payloads"),
  };
  for (const auto *Key : Keys)
    if (Raw == QLatin1String(Key))
      return tr(Key);
  return Raw;
}

bool X87CapabilitiesModel::setReport(const QJsonObject &Value, QString &Error) {
  clear();
  Error = incompatibleReport();
  // Schema 1 is the shared public report contract, not a GUI capability list.
  if (Value.value("schema_version") != QJsonValue(1) ||
      !strings(Value, {"scope", "matrix_contract", "precision", "evidence"}))
    return false;
  for (const auto *Key : {"forms", "coverage", "source_paths"})
    if (!Value.value(Key).isArray() || Value.value(Key).toArray().isEmpty())
      return false;
  QSet<QByteArray> Seen;
  for (const auto &Item : Value.value("forms").toArray()) {
    const auto F = Item.toObject();
    if (!strings(F, {"id", "mnemonic", "coverage_class"}) ||
        !F.value("operands").isString() || !unique(F, {"id"}, Seen))
      return false;
  }
  Seen.clear();
  for (const auto &Item : Value.value("coverage").toArray()) {
    const auto C = Item.toObject();
    if (!strings(C, CoverageDimensions) ||
        !strings(C,
                 {"numerical", "architectural_state", "profile", "reason"}) ||
        !C.value("implemented").isBool() ||
        !C.value("requirements").isString() ||
        !C.value("test_sources").isString() ||
        !unique(C, CoverageDimensions, Seen))
      return false;
  }
  Seen.clear();
  for (const auto &Item : Value.value("source_paths").toArray()) {
    const auto S = Item.toObject();
    if (!strings(S, SourceDimensions) ||
        !strings(S, {"long_double", "call_contract"}) ||
        !S.value("available").isBool() || !S.value("default_path").isBool() ||
        !unique(S, SourceDimensions, Seen))
      return false;
  }
  beginResetModel();
  Report = Value;
  Forms = Value.value("forms").toArray();
  selectCells();
  endResetModel();
  Error.clear();
  return true;
}

void X87CapabilitiesModel::clear() {
  beginResetModel();
  Report = {};
  Forms = {};
  Cells.clear();
  endResetModel();
}

void X87CapabilitiesModel::setDimensions(const QJsonObject &Value) {
  Dimensions = Value;
  selectCells();
  if (!Forms.isEmpty())
    emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
}

void X87CapabilitiesModel::selectCells() {
  Cells.clear();
  for (const auto &Item : Report.value("coverage").toArray()) {
    const auto C = Item.toObject();
    if (matches(C, Dimensions, CoverageDimensions))
      Cells.insert(C.value("coverage_class").toString(), C);
  }
}

QStringList X87CapabilitiesModel::values(const QString &Dimension) const {
  QSet<QString> Values;
  for (const auto &Item :
       Report
           .value(Dimension == QLatin1String("abi") ? "source_paths"
                                                    : "coverage")
           .toArray())
    Values.insert(Item.toObject().value(Dimension).toString());
  Values.remove(QString());
  QStringList Result(Values.begin(), Values.end());
  Result.sort();
  return Result;
}

QJsonObject X87CapabilitiesModel::form(int Row) const {
  return Row >= 0 && Row < Forms.size() ? Forms.at(Row).toObject()
                                        : QJsonObject{};
}

QJsonObject X87CapabilitiesModel::capability(int Row) const {
  return Cells.value(form(Row).value("coverage_class").toString());
}

QJsonObject X87CapabilitiesModel::sourcePath() const {
  for (const auto &Item : Report.value("source_paths").toArray())
    if (matches(Item.toObject(), Dimensions, SourceDimensions))
      return Item.toObject();
  return {};
}

int X87CapabilitiesModel::rowCount(const QModelIndex &Parent) const {
  return Parent.isValid() ? 0 : Forms.size();
}
int X87CapabilitiesModel::columnCount(const QModelIndex &Parent) const {
  return Parent.isValid() ? 0 : 6;
}

QVariant X87CapabilitiesModel::data(const QModelIndex &Index, int Role) const {
  if (!Index.isValid() || Index.row() >= rowCount() ||
      (Role != Qt::DisplayRole && Role != Qt::ToolTipRole &&
       Role != Qt::UserRole))
    return {};
  const auto F = form(Index.row());
  const auto C = capability(Index.row());
  const auto Column = Index.column();
  // Keep the provider's status available for copying into the filter
  // even in a translated interface. Profiles and operands are identifiers.
  if (Role == Qt::ToolTipRole && C.isEmpty())
    return tr("This combination is not listed; it is unsupported.");
  if (Role == Qt::ToolTipRole && Column < 3) {
    const auto Code = C.value("reason").toString();
    const auto Text = reportText(Code);
    return Code == Text ? Code : Text + QLatin1Char('\n') + Code;
  }
  switch (Column) {
  case 0:
    return F.value("mnemonic").toString();
  case 1:
    return F.value("operands").toString();
  case 2:
    return C.isEmpty()                       ? tr("Unlisted")
           : C.value("implemented").toBool() ? tr("Yes")
                                             : tr("No");
  case 3:
  case 4:
  case 5: {
    const auto Raw =
        Column == 5 ? C.value("profile").toString("unqualified")
                    : C.value(Column == 3 ? "numerical" : "architectural_state")
                          .toString("unsupported");
    if (Role == Qt::ToolTipRole)
      return Raw;
    const auto Display = Column == 5 && Raw != QLatin1String("unqualified")
                             ? Raw
                             : reportText(Raw);
    if (Role == Qt::UserRole && Display != Raw)
      return Display + QLatin1Char('\n') + Raw;
    return Display;
  }
  default:
    return {};
  }
}

QVariant X87CapabilitiesModel::headerData(int Section,
                                          Qt::Orientation Orientation,
                                          int Role) const {
  if (Orientation != Qt::Horizontal || Role != Qt::DisplayRole)
    return {};
  switch (Section) {
  case 0:
    return tr("Instruction");
  case 1:
    return tr("Operands");
  case 2:
    return tr("Implemented");
  case 3:
    return tr("Numerical result");
  case 4:
    return tr("Architectural state");
  case 5:
    return tr("Profile");
  default:
    return {};
  }
}
} // namespace neverd::gui
