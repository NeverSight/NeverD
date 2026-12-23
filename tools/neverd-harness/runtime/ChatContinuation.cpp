//===- ChatContinuation.cpp - Streamed text and structured joins ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate restart, overlap and edit receipts before releasing a suffix.
//===----------------------------------------------------------------------===//
#include "CsvRows.h"
#include "HarnessLoop.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace neverd::harness {
namespace {
constexpr QStringView kReplayPrefix = u"[replay-";
constexpr QStringView kCompletionPrefix = u"[done-";
constexpr QStringView kVerbatimPrefix = u"[verbatim-";
constexpr QStringView kOmitPrefix = u"[omit-";
constexpr QStringView kKeepPrefix = u"[keep-";
constexpr QStringView kRepeatPrefix = u"[repeat-";
constexpr QStringView kExceptionPrefix = u"[exception-";

QString boundaryMarker(QStringView prefix) {
  return prefix.toString() +
         QUuid::createUuid().toString(QUuid::Id128).left(8) + "]";
}

// A model may treat a clipped value as complete. Offer the receipt only
// for a whole literal word supplied at a sentence end by the current user,
// never for a number, an identifier or a value recalled from older turns.
bool literalEnding(QStringView prompt, QStringView tail) {
  const auto word = tail.sliced(tail.lastIndexOf(u' ') + 1);
  if (word.isEmpty() || !std::all_of(word.begin(), word.end(),
                                     [](QChar ch) { return ch.isLetter(); }))
    return false;
  const auto at = prompt.lastIndexOf(word);
  if (at < 0 || (at && !prompt[at - 1].isSpace()))
    return false;
  const auto rest = prompt.sliced(at + word.size());
  return rest.isEmpty() || (QStringView(u".!?。！？").contains(rest.front()) &&
                            (rest.size() == 1 || rest[1].isSpace()));
}

// A cut just after a decimal separator leaves two complete fields for
// checking a replay. Never use a lone number as an overlap to remove.
QStringView decimalTail(QStringView draft) {
  static const QRegularExpression separatedNumbers(
      QStringLiteral(R"( ([0-9]+ [0-9]+ )\z)"));
  if (!draft.endsWith(u' '))
    return {};
  const auto end = draft.right(model_limits::kContinuationTailCharacters);
  return separatedNumbers.matchView(end).capturedView(1);
}

bool decimalCursor(QStringView text) {
  constexpr auto size = model_limits::kContinuationTailCharacters;
  return text.size() >= size &&
         std::ranges::all_of(text.first(size),
                             [](QChar c) { return c == u' ' || c.isDigit(); });
}

// Recognize a run only when the current question supplies exactly two
// unsigned bounds and the draft itself establishes the order and spacing.
// The cursor checks model output. It never supplies missing answer text.
struct DecimalRun {
  qint64 Field, End, Step;
  qsizetype Printed;
  QStringView Closing;
  bool AfterEnd;

  // A gap in the run and an intact run ending without a possible
  // label have different evidence. Only the latter can stand on its own.
  struct Omission {
    QString Number, Label;
  };
  bool accepts(QStringView suffix, bool limited,
               Omission *difference = nullptr) const {
    auto field = Field;
    auto printed = Printed;
    while (!AfterEnd) {
      const auto spelling = QString::number(field);
      const auto remaining = QStringView(spelling).sliced(printed);
      if (suffix.size() < remaining.size())
        return limited && remaining.startsWith(suffix);
      if (!suffix.startsWith(remaining)) {
        if (!difference || !difference->Number.isEmpty() || printed ||
            field == End)
          return false;
        difference->Number = spelling;
        field += Step;
        continue;
      }
      suffix = suffix.sliced(remaining.size());
      if (suffix.isEmpty()) {
        if (difference && difference->Number.isEmpty() && field == End &&
            !Closing.isEmpty()) {
          difference->Label = Closing.toString();
          return true;
        }
        return limited || (field == End && Closing.isEmpty());
      }
      if (!suffix.startsWith(u' '))
        return false;
      suffix = suffix.sliced(1);
      if (field == End)
        break;
      field += Step;
      printed = 0;
    }
    if (Closing.isEmpty())
      return !difference &&
             (suffix.isEmpty() ? limited : !suffix.front().isDigit());
    return limited ? Closing.startsWith(suffix) : suffix == Closing;
  }
};

std::optional<DecimalRun> decimalRun(QStringView prompt, QStringView draft) {
  static const QRegularExpression number(QStringLiteral("[0-9]+"));
  auto fields = number.globalMatchView(prompt);
  qsizetype afterBounds = 0;
  auto bound = [&]() -> std::optional<qint64> {
    if (!fields.hasNext())
      return {};
    const auto match = fields.next();
    afterBounds = match.capturedEnd();
    const auto digits = match.capturedView();
    bool ok = false;
    const auto value = digits.toLongLong(&ok);
    if (!ok || (digits.size() > 1 && digits.startsWith(u'0')) ||
        (match.capturedStart() && prompt[match.capturedStart() - 1] == u'-'))
      return {};
    return value;
  };
  const auto first = bound(), end = bound();
  if (!first || !end || *first == *end || fields.hasNext())
    return {};
  const qint64 step = *first < *end ? 1 : -1;
  auto field = *first;
  qsizetype complete = 0;
  bool afterEnd = false;
  for (auto space = draft.indexOf(u' '); space >= 0;
       space = draft.indexOf(u' ')) {
    if (draft.first(space) != QString::number(field))
      return {};
    draft = draft.sliced(space + 1);
    ++complete;
    if (field == *end) {
      if (!draft.isEmpty())
        return {};
      afterEnd = true;
      break;
    }
    field += step;
  }
  const auto current = QString::number(field);
  if (complete < 2 || !QStringView(current).startsWith(draft))
    return {};
  // A standalone literal identifier at a sentence end is also a boundary.
  // Do not guess a label from prose, another turn or several candidates.
  static const QRegularExpression symbol(
      QStringLiteral(R"((?:^|\s)(\p{Lu}{2,})(?=[.!?。！？](?:\s|$)|$))"));
  auto labels = symbol.globalMatchView(prompt, afterBounds);
  QStringView closing;
  if (labels.hasNext()) {
    const auto label = labels.next();
    if (!labels.hasNext())
      closing = label.capturedView(1);
  }
  return DecimalRun{field, *end, step, draft.size(), closing, afterEnd};
}

// Select two unchanged spans of an already checked, consecutive suffix.
// The field and its following separator must both still be private. Neither
// a partly published field nor the final bound is eligible. Compare exact
// spellings, not parsed numbers (signs, padding and extra controls fail).
QString omitPrivateField(QStringView suffix, QStringView field,
                         bool atBoundary) {
  if (field.isEmpty())
    return {};
  for (qsizetype start = 0; start < suffix.size();) {
    const auto end = suffix.indexOf(u' ', start);
    if (end < 0)
      break;
    if ((start || atBoundary) && suffix.sliced(start, end - start) == field) {
      auto selected = suffix.first(start).toString();
      selected += suffix.sliced(end + 1);
      return selected;
    }
    start = end + 1;
  }
  return {};
}

// A generated decimal row has no source cursor. Only a uniform draft can
// establish its separator. Compare the actual join and following fields;
// never trim or rewrite whitespace in the public answer.
bool conflictsWithFieldSpacing(QStringView draft, QStringView suffix,
                               bool limited) {
  bool separated = draft.endsWith(u' ');
  bool inLabel = false;
  for (const auto c : suffix) {
    if (c.isSpace()) {
      if (separated || c != u' ')
        return true;
      separated = true;
    } else {
      // A final label can follow the numbers. Do not impose the field
      // layout on subsequent prose.
      if (inLabel && separated)
        return false;
      inLabel |= !c.isDigit();
      separated = false;
    }
  }
  // A cutoff may land on the separator before the next field.
  return !limited && separated;
}

// A conflict with the requested overlap is not permission to erase it.
// Return a comparison candidate only. Even an empty candidate means the
// join needs confirmation; nullopt means no conflict.
std::optional<QStringView> disputedFieldSuffix(QStringView pair,
                                               QStringView reply) {
  if (reply.startsWith(u' ') && reply.sliced(1).startsWith(pair))
    return reply.sliced(1 + pair.size());
  const auto suffix =
      reply.startsWith(pair) ? reply.sliced(pair.size()) : reply;
  if (suffix.startsWith(pair))
    return suffix.sliced(pair.size());
  const auto last = pair.sliced(pair.indexOf(u' ') + 1);
  if (suffix.startsWith(last) && decimalCursor(suffix))
    return suffix.sliced(last.size());
  return std::nullopt;
}

// Compare only the unconsumed part of a unique source line. An edit may
// change the separator at the cut. It must not silently jump to a later
// field or repeat the entire remaining line. Never patch a literal reply.
bool disputedSourceTail(QStringView draft, QStringView next, QStringView suffix,
                        bool marked) {
  if (const auto pair = decimalTail(draft); !pair.isEmpty()) {
    const auto last = pair.sliced(pair.indexOf(u' ') + 1);
    const auto text = suffix.trimmed();
    // A receipt alone cannot turn a replay of the last field into
    // progress. A genuine repeated pair may already be in the source.
    if ((text == last.chopped(1) || text == pair.chopped(1)) &&
        text != next.trimmed())
      return true;
    if (suffix.startsWith(pair) && !next.startsWith(pair))
      return true;
    if (!marked &&
        ((suffix.startsWith(u' ') && suffix.sliced(1).startsWith(pair)) ||
         (suffix.startsWith(last) && !next.startsWith(last))))
      return true;
  }
  constexpr auto size = model_limits::kContinuationTailCharacters;
  if (next.startsWith(u' ')) {
    next = next.sliced(1);
    if (suffix.startsWith(u' '))
      suffix = suffix.sliced(1);
  }
  if (next.size() < size || !next.front().isDigit() || next.contains(u'\n') ||
      next.contains(u'\r'))
    return false;
  if (suffix.startsWith(u' '))
    return suffix.sliced(1).startsWith(next.first(size));
  if (suffix.size() < next.size())
    return suffix.size() >= size && next.endsWith(suffix) &&
           next[next.size() - suffix.size() - 1] == u' ';
  return suffix.startsWith(next) && suffix.size() == next.size() * 2 + 1 &&
         suffix[next.size()] == u' ' && suffix.endsWith(next);
}

// A clipped reply can repeat the cut before supplying an exact part
// of the remaining row. Count only model-written bytes that line up
// after one bounded echo. This never authorizes a splice: the entire
// reply stays private unless a fresh selector confirms the source.
QString pendingAfterEcho(QStringView draft, QStringView next,
                         QStringView reply) {
  constexpr auto size = model_limits::kContinuationTailCharacters;
  if (next.size() < size)
    return {};
  const auto overlap = reply.left(2 * size).indexOf(next.first(size));
  if (overlap <= 0 || !draft.endsWith(reply.first(overlap)))
    return {};
  const auto candidate = reply.sliced(overlap);
  return next.startsWith(candidate) ? candidate.toString() : QString{};
}

// References bind an address, not an operation. A bare pair of labels
// or a repeated target still disables the whole-line shortcut, but does
// not identify an instruction with a unique editable space.
struct FieldReference {
  bool Cited = false;
  qsizetype Space = -1;
};

FieldReference fieldReference(QStringView preamble, QStringView line) {
  static const QRegularExpression number(QStringLiteral("[0-9]+"));
  auto fields = number.globalMatchView(preamble);
  if (!fields.hasNext())
    return {};
  const auto left = fields.next().capturedView();
  if (!fields.hasNext())
    return {};
  const auto right = fields.next().capturedView();
  if (fields.hasNext())
    return {};
  const auto pair = left.toString() + u' ' + right;
  FieldReference result;
  for (auto at = line.indexOf(pair); at >= 0; at = line.indexOf(pair, at + 1)) {
    const auto end = at + pair.size();
    if ((at && line[at - 1] != u' ') ||
        (end < line.size() && line[end] != u' '))
      continue;
    if (result.Cited)
      return {true, -1};
    result = {true, at + left.size()};
  }
  if (!std::ranges::any_of(preamble, [](QChar c) { return c.isLetter(); }))
    result.Space = -1;
  return result;
}

// A literal can select the edit only by delivering the entire expected
// suffix. Even a marked replay of a single field would change the result.
// Until then a length stop can advance at most to the unresolved space.
bool matchesReferencedEdit(QStringView next, QStringView suffix,
                           qsizetype space, bool limited) {
  if (limited)
    return suffix.size() <= space && next.startsWith(suffix);
  return space >= 0 && suffix.size() + 1 == next.size() &&
         suffix.startsWith(next.first(space)) &&
         suffix.sliced(space) == next.sliced(space + 1);
}

// A provider stop is not proof that the remaining fields were delivered.
// Only a length stop may advance by a proper prefix. Check this before
// publishing even one chunk: the same reply can run past the source end.
bool conflictsWithLine(QStringView draft, QStringView next, QStringView suffix,
                       bool literal, bool limited) {
  constexpr auto size = model_limits::kContinuationTailCharacters;
  const auto tail = draft.right(size);
  // Matching every digit isn't enough to publish a collapsed row. A
  // deliberate bulk edit can still be confirmed by a second marked reply.
  if (literal && !limited && next.count(u' ') > suffix.count(u' ') + 1 &&
      next.toString().remove(u' ') == suffix.toString().remove(u' '))
    return true;
  if (next.startsWith(u' ') && !suffix.startsWith(u' ')) {
    next = next.sliced(1);
    // An explicit edit can join the first field to the draft. Require
    // that field in full: an unrelated short number is not a join.
    const auto end = next.indexOf(u' ');
    if (literal && !limited && end > 0 && suffix.size() <= next.size() &&
        suffix.startsWith(next.first(end + 1)))
      return false;
  }
  // A clipped fragment cannot declare an intentional repeat or edit.
  if (limited)
    return !next.startsWith(suffix);
  if (suffix == next)
    return false;
  if (!literal || suffix.startsWith(next) || suffix.startsWith(tail))
    return true;

  // A marked short repetition at the cut can be deliberate. The
  // separate field check still catches an echo of the requested pair.
  if (suffix.endsWith(next)) {
    const auto repeated = suffix.first(suffix.size() - next.size());
    if (repeated.size() < size && draft.endsWith(repeated))
      return false;
  }
  // A spacing edit may preserve every digit. Other changes need an
  // explicit confirmation, not a guess based on the user's language.
  return next.toString().remove(u' ') != suffix.toString().remove(u' ');
}

// A length stop may split a literal, escape or number. Use the same JSON
// grammar as the final check, without building a DOM. Only a failure at
// end-of-input can still be repaired by appending more bytes.
class JsonCut final : public nlohmann::json_sax<plugin::Json> {
  using Json = plugin::Json;

public:
  std::size_t ErrorAt = 0;
  bool null() override { return true; }
  bool boolean(bool) override { return true; }
  bool number_integer(Json::number_integer_t) override { return true; }
  bool number_unsigned(Json::number_unsigned_t) override { return true; }
  bool number_float(Json::number_float_t, const Json::string_t &) override {
    return true;
  }
  bool string(Json::string_t &) override { return true; }
  bool binary(Json::binary_t &) override { return true; }
  bool start_object(std::size_t) override { return true; }
  bool key(Json::string_t &) override { return true; }
  bool end_object() override { return true; }
  bool start_array(std::size_t) override { return true; }
  bool end_array() override { return true; }
  bool parse_error(std::size_t at, const std::string &,
                   const Json::exception &) override {
    ErrorAt = at;
    return false;
  }
};

bool acceptsJsonCut(const QString &text, bool limited) {
  const auto bytes = text.toUtf8();
  if (bytes.contains('\0'))
    return false;
  if (!limited)
    return plugin::Json::accept(bytes.begin(), bytes.end());
  JsonCut cut;
  return plugin::Json::sax_parse(bytes.begin(), bytes.end(), &cut) ||
         cut.ErrorAt > static_cast<std::size_t>(bytes.size());
}

// A text continuation may restart the whole draft or replay its final
// Markdown section. Match complete headings and the exact text after them,
// never a common word, a repeated line of verse or a line inside code.
qsizetype replayLength(QStringView draft, QStringView reply,
                       qsizetype requested, QStringView marker,
                       bool allowPartial = false) {
  // A framed suffix is literal. Its first line may legitimately be the
  // entire draft or the last Markdown section. An absent marker gives us
  // no authority to erase any bytes.
  // Regeneration may include the separator immediately before the
  // verified overlap. It must match the *whole* requested value too.
  if (!marker.isEmpty() && requested && draft.size() > requested) {
    const auto longer = draft.right(requested + 1);
    if ((longer.front() == u',' || longer.front() == u'\n') &&
        reply.startsWith(longer))
      return longer.size();
  }
  if (!marker.isEmpty())
    return reply.startsWith(marker) ||
                   (allowPartial && marker.startsWith(reply))
               ? marker.size()
               : 0;
  if (reply.startsWith(draft))
    return draft.size();
  if (requested) {
    const auto tail = draft.right(requested);
    if (reply.startsWith(tail) || (allowPartial && tail.startsWith(reply)))
      return requested;
  }
  const auto start = draft.lastIndexOf(u"\n#");
  if (start < 0 || draft.contains(u"```") || draft.contains(u"~~~"))
    return 0;
  const auto section = draft.sliced(start + 1);
  const auto end = section.indexOf(u'\n');
  if (end < 0)
    return 0;
  const auto heading = section.first(end);
  qsizetype hashes = 0;
  while (hashes < heading.size() && heading[hashes] == '#')
    ++hashes;
  if (hashes > 6 || hashes == heading.size() ||
      (heading[hashes] != ' ' && heading[hashes] != '\t') ||
      heading.sliced(hashes).trimmed().isEmpty())
    return 0;
  return reply.startsWith(section) ||
                 (allowPartial && section.startsWith(reply))
             ? section.size()
             : 0;
}
} // namespace

void HarnessLoop::appendText(const QString &text, const ModelTurn *final) {
  // Messages opens a content block with an empty delta. Only the terminal
  // event can flush a pending join without supplying any more text.
  if (text.isEmpty() && !final)
    return;
  const auto offset = StreamedText.size();
  StreamedText += text;
  // A completion receipt is control data, not another part of the answer.
  // Wait for the terminal status even if the marker arrives in one delta.
  if (!CompletionMarker.isEmpty() &&
      (CompletionMarker.startsWith(StreamedText) ||
       StreamedText.startsWith(kCompletionPrefix)))
    return;
  // Keep the unverified structured suffix out of the transcript and autosaves.
  // A correction must not append to text we already showed and discarded.
  if (Delivery.active() || structured() || ReissuingWord ||
      Calculation != CalculationPhase::Off)
    return;
  if (!MatchingLength) {
    emit textDelta(text);
    return;
  }
  // An exact first chunk can still be followed by a second copy of the
  // whole suffix. Keep the candidate out of deltas and autosaves until the
  // terminal event, including on a retry that supplies the right marker.
  if (VerifyFieldSuffix || SourceTailAt >= 0) {
    if (!final)
      return;
    const QStringView raw(StreamedText);
    // A source selection must be the entire completed response. Never
    // stream a partial, stale, clipped or mixed control frame as text.
    // On a disputed run only the exact checked remainder can also be
    // reissued literally. Leave every other reply private for selection.
    if (!ExceptionChoice.RepeatField.isEmpty() &&
        (!raw.startsWith(JoinMarker) ||
         raw.sliced(JoinMarker.size()) != DisputedSuffix ||
         final->OutputLimited))
      return;
    if (!ExceptionChoice.OmitField.isEmpty() ||
        raw.contains(kExceptionPrefix) || kExceptionPrefix.startsWith(raw))
      return;
    if (DecimalLine) {
      for (auto control : {kVerbatimPrefix, kOmitPrefix, kKeepPrefix})
        if (raw.contains(control) || control.startsWith(raw))
          return;
    }
    const auto &literal = VerifyFieldSuffix ? AlternateMarker : JoinMarker;
    if (raw.indexOf(literal, 1) >= 0)
      return;
    const bool marked = raw.startsWith(literal);
    const auto run = CheckFieldSpacing ? decimalRun(Prompt, ContinuationPrefix)
                                       : std::nullopt;
    auto suffix = raw;
    if (marked) {
      suffix = raw.sliced(literal.size());
      if (suffix.trimmed().isEmpty())
        return;
    } else if (VerifyFieldSuffix && RequestedOverlap &&
               ContinuationPrefix.endsWith(u' ')) {
      const auto pair = QStringView(ContinuationPrefix).right(RequestedOverlap);
      if (const auto candidate = disputedFieldSuffix(pair, raw)) {
        // A generated sequence has no source to consult. Keep the whole
        // remainder private for comparison with the independent retry.
        // A second echo, a partial stream or a short fragment proves nothing.
        const auto last = pair.sliced(pair.indexOf(u' ') + 1);
        if (!final->OutputLimited && final->Text == raw &&
            decimalCursor(*candidate) && candidate->front().isDigit() &&
            !candidate->startsWith(last) && !candidate->startsWith(pair) &&
            !candidate->startsWith(ContinuationPrefix) &&
            !candidate->contains(u"[join-") &&
            !candidate->contains(kKeepPrefix) &&
            !candidate->contains(kRepeatPrefix) &&
            (!CheckFieldSpacing ||
             !conflictsWithFieldSpacing(ContinuationPrefix, *candidate,
                                        false)) &&
            (!run || run->accepts(*candidate, false)) &&
            !Prompt.contains(ContinuationPrefix)) {
          DisputedSuffix = candidate->toString();
          // Only an actual extra field (not a padded or doubled pair)
          // offers two possible readings. Keep both spans as received.
          // An ordinary join marker says nothing about user intent.
          if (run && final->TextOnly && final->Error.isEmpty() &&
              (raw.size() == last.size() + candidate->size() ||
               (raw.startsWith(pair) &&
                raw.size() == pair.size() + last.size() + candidate->size()))) {
            ExceptionChoice.Suffix = DisputedSuffix;
            ExceptionChoice.Receipt = boundaryMarker(kKeepPrefix);
            ExceptionChoice.RepeatField = boundaryMarker(kRepeatPrefix);
            ExceptionChoice.WithRepeat =
                raw.right(last.size() + candidate->size()).toString();
          }
        }
        return;
      }
    } else if (!AlternateMarker.isEmpty() && raw.startsWith(AlternateMarker)) {
      suffix = raw.sliced(AlternateMarker.size());
    }
    if (CheckFieldSpacing) {
      // Validate what will actually be appended, not the echoed anchor
      // or control frame. A marker cannot excuse an extra separator.
      if (!marked)
        suffix = raw.sliced(replayLength(ContinuationPrefix, raw,
                                         RequestedOverlap, JoinMarker));
      if (conflictsWithFieldSpacing(ContinuationPrefix, suffix,
                                    final->OutputLimited))
        return;
      const bool accepted = !run || run->accepts(suffix, final->OutputLimited);
      // An intact run proves spacing and order, not that every field was
      // requested. A worded instruction can exclude a value without a third
      // decimal literal. Hold the suffix and ask about the instruction alone
      // on the existing boundary retry. A bare pair of bounds needs no vote.
      if (run && accepted && !RetryingBoundary && !final->OutputLimited &&
          final->TextOnly && final->Text == raw && final->Error.isEmpty() &&
          run->Closing.isEmpty() && !run->AfterEnd && !suffix.isEmpty() &&
          std::ranges::all_of(
              suffix,
              [](QChar c) { return c == u' ' || (c >= u'0' && c <= u'9'); }) &&
          std::ranges::any_of(QStringView(Prompt),
                              [](QChar c) { return c.isLetter(); })) {
        ExceptionChoice = {suffix.toString(),
                           {},
                           {},
                           boundaryMarker(kKeepPrefix),
                           boundaryMarker(kOmitPrefix)};
        return;
      }
      if (!accepted) {
        // The model can choose this exact, private candidate only on the
        // existing boundary retry. Do not accept mixed, partial or stale
        // replies, or give a receipt for an early stop or a duplicate.
        bool literalEnd = false;
        if (!RetryingBoundary && !final->OutputLimited && final->TextOnly &&
            final->Text == raw && final->Error.isEmpty() &&
            !suffix.contains(u"[join-")) {
          DecimalRun::Omission missing;
          if (run->accepts(suffix, false, &missing)) {
            // An explicit literal finish is meaningful only after checking
            // every field through the bound, never across a numeric gap.
            literalEnd = marked && !missing.Label.isEmpty();
            if (!literalEnd)
              ExceptionChoice = {suffix.toString(),
                                 missing.Number,
                                 missing.Label,
                                 boundaryMarker(kExceptionPrefix),
                                 {}};
          }
        }
        if (!literalEnd)
          return;
      }
    }
    if (SourceTailAt >= 0) {
      const auto next = QStringView(Prompt).sliced(SourceTailAt);
      if (Edit.Space >= 0) {
        if (!VerifyFieldSuffix && raw.startsWith(AlternateMarker))
          return;
        const auto space = Edit.Space - SourceTailAt;
        if (!matchesReferencedEdit(next, suffix, space, final->OutputLimited)) {
          // A clipped literal can run past the disputed space. Neither
          // version of the gap is confirmed. Retain only the bytes the
          // model actually supplied that are common to both operations.
          if (!RetryingBoundary && !Edit.Omit.isEmpty() &&
              final->OutputLimited && final->Text == raw && space > 0 &&
              suffix.size() > space && suffix.size() <= next.size() &&
              suffix.startsWith(next.first(space)) &&
              (next.startsWith(suffix) ||
               next.sliced(space + 1).startsWith(suffix.sliced(space))))
            Edit.Pending = suffix.first(space).toString();
          return;
        }
      }
      if (disputedSourceTail(ContinuationPrefix, next, suffix, marked) ||
          (DecimalLine && conflictsWithLine(ContinuationPrefix, next, suffix,
                                            marked, final->OutputLimited))) {
        // A new gap on retry does not confirm an earlier edit. Nor can
        // a truncated answer confirm the end of a disputed row.
        if (!RetryingBoundary) {
          if (!final->OutputLimited)
            DisputedSuffix = suffix.toString();
          else if (!SourceMarker.isEmpty() && final->Text == raw)
            Edit.Pending = pendingAfterEcho(ContinuationPrefix, next, suffix);
          return;
        }
        if (!marked || final->OutputLimited || suffix != DisputedSuffix)
          return;
      }
    }
  }
  // The wire and the public draft must never diverge on an unverified
  // boundary. Keep partial, stale and conflicting receipts out of both
  // deltas and autosaves. A bare cursor could also be an intentional edit.
  if (RetryingBoundary && BoundaryCursor.isEmpty() &&
      !StreamedText.startsWith(JoinMarker))
    return;
  if (!BoundaryCursor.isEmpty()) {
    const QStringView raw(StreamedText);
    const bool replay = AlternateMarker.startsWith(kReplayPrefix);
    if (raw.startsWith(AlternateMarker)) {
      const auto rest = raw.sliced(AlternateMarker.size());
      const bool supplied = !replay && rest.startsWith(u' ');
      if (!rest.sliced(supplied ? 1 : 0).startsWith(BoundaryCursor))
        return;
      if (replay) {
        // Only an exact marked restart can consume a whole short row.
        AlternateMarker += BoundaryCursor;
      } else if (!supplied) {
        ContinuationPrefix += u' ';
        RecoveryDetail["copySpaces"] =
            RecoveryDetail.value("copySpaces").toInt() + 1;
        emit textDelta(" ");
      }
    } else if (!raw.startsWith(JoinMarker) &&
               (RetryingBoundary || raw.startsWith(u'[') ||
                (!replay && (raw.startsWith(BoundaryCursor) ||
                             BoundaryCursor.startsWith(raw))))) {
      return;
    }
    BoundaryCursor.clear();
  }
  // An intentionally repeated overlap is literal, even if it starts with
  // the complete draft. The same rule applies to a verified copy receipt.
  if (!AlternateMarker.isEmpty()) {
    if (!final && AlternateMarker.startsWith(StreamedText))
      return;
    if (StreamedText.startsWith(AlternateMarker)) {
      JoinMarker = AlternateMarker;
      RequestedOverlap = 0;
    }
  }
  // Compare each delta only to the pending candidate. On the first
  // mismatch we can still switch from a full replay to a section replay.
  const auto candidate =
      JoinMarker.isEmpty()
          ? QStringView(ContinuationPrefix).right(MatchingLength)
          : QStringView(JoinMarker);
  if (!final && offset <= candidate.size() &&
      candidate.mid(offset).startsWith(text))
    return;
  const auto skip = replayLength(ContinuationPrefix, StreamedText,
                                 RequestedOverlap, JoinMarker, true);
  MatchingLength = skip > StreamedText.size() ? skip : 0;
  if (skip < StreamedText.size())
    emit textDelta(StreamedText.mid(skip));
}

QString HarnessLoop::visibleDraft() const {
  // While matching a possible replay, appendText hasn't shown those bytes.
  if (MatchingLength || structured())
    return ContinuationPrefix;
  return ContinuationPrefix +
         StreamedText.mid(replayLength(ContinuationPrefix, StreamedText,
                                       RequestedOverlap, JoinMarker));
}

QJsonArray HarnessLoop::continuationInput(const ModelProfile &profile,
                                          const QString &instructions,
                                          qint64 &estimate) {
  RequestedOverlap = 0;
  SourceTailAt = -1;
  DecimalLine = CheckFieldSpacing = false;
  SourceMarker.clear();
  if (RetryingBoundary) {
    Edit.Omit.clear();
    Edit.Keep.clear();
  } else {
    Edit = {};
  }
  BoundaryCursor.clear();
  VerifyFieldSuffix = false;
  QJsonArray input{ProviderCodec::message("user", Prompt)};
  // A one-word answer at a length stop is indistinguishable from an
  // echo if we include it as an anchor. Re-ask the original question
  // without showing the draft, within the same tool-free follow-up.
  constexpr auto size = model_limits::kContinuationTailCharacters;
  const QStringView draft(continuationDraft());
  const bool shortLine = draft.size() <= size;
  ReissuingWord = Profile.deepSeekFamily() && shortLine && !draft.isEmpty() &&
                  !Delivery.active() && !structured() &&
                  !draft.contains(u' ') && literalEnding(Prompt, draft);
  static const QRegularExpression json(
      QStringLiteral(R"((?<![a-z0-9_])json(?![a-z0-9_]))"),
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression csv(
      QStringLiteral(R"((?<![a-z0-9_])csv(?![a-z0-9_]))"),
      QRegularExpression::CaseInsensitiveOption);
  // A reasoning-only response says nothing about the requested length or
  // format. The next window can itself be continued. Never ask DeepSeek to
  // shorten a complete list, drop delimiters or paraphrase source material.
  if (ContinuationPrefix.isEmpty() && Profile.deepSeekFamily()) {
    input.append(ProviderCodec::message(
        "user",
        "The previous response contained no visible answer. Start the "
        "answer directly in the requested format. Include every required "
        "item in full and in order. Do not abbreviate, skip items or "
        "use ellipses to fit this response. For verbatim text preserve "
        "spacing and punctuation. For JSON or CSV preserve all nesting, "
        "fields and delimiters. Add no extra commentary."));
  } else if (RetryingEmpty) {
    input.append(ProviderCodec::message(
        "user", "The previous response contained no visible answer. Give a "
                "concise plain text answer to the original question."));
  } else if (ContinuationPrefix.isEmpty()) {
    input.append(ProviderCodec::message(
        "user", "The previous reply reached the output limit. Reason briefly "
                "and give a shorter reply in plain text."));
  } else if (!ReissuingWord) {
    input.append(ProviderCodec::message("assistant", continuationDraft()));
    // The tail locates the join; it is not the whole task. In long chats
    // a model can finish a list but omit or paraphrase a requested ending.
    QString resume = "Continue exactly where the text stopped. ";
    if (Profile.deepSeekFamily() &&
        (!PastGroups.isEmpty() || !CheckpointPreview.isEmpty()))
      resume += "Finish all parts and the requested ending. Keep exact "
                "spelling, spacing and punctuation. Later corrections win. ";
    // A new message can lose its leading space at the gateway (e.g. "52"
    // followed by "53" becomes "5253"). Put the join *inside* the reply.
    // Match only an explicitly requested, exact public tail. Never infer
    // whitespace or remove an arbitrary overlap from code or repeated lines.
    const auto end = shortLine ? draft : draft.right(size);
    const auto space = end.indexOf(u' ');
    // A source cursor is a location, not evidence of copy intent. A
    // translation, edit or repetition may have exactly the same prefix.
    const QStringView source(Prompt);
    auto at =
        Profile.deepSeekFamily() && (!shortLine || draft.front().isDigit())
            ? source.indexOf(draft)
            : -1;
    const bool uniqueMatch = at >= 0 && at == source.lastIndexOf(draft);
    // A short draft can still identify a unique final decimal line.
    // Do not turn a short prose match into a forward hint or a selector.
    const bool sourceLine =
        uniqueMatch && (!at || source[at - 1] == u'\n') &&
        at + draft.size() < source.size() && source.back().isDigit() &&
        std::ranges::all_of(
            source.sliced(at),
            [](QChar c) { return c == u' ' || (c >= u'0' && c <= u'9'); });
    if (shortLine && !sourceLine)
      at = -1;
    const bool unique = at >= 0 && uniqueMatch;
    const bool fenced = draft.contains(u"```") || draft.contains(u"~~~");
    const bool multiline = end.contains(u'\n') || end.contains(u'\r');
    const auto spacedTail = decimalTail(draft);
    // A punctuation-only opening ("[", "*", "(") or a whole row can
    // start the very next fragment too. Ask for a separate boundary.
    const auto trimmed = draft.trimmed();
    if (Delivery.active()) {
      Format = Delivery.kind() == ChatDelivery::Kind::Json ? TextFormat::Json
               : Delivery.kind() == ChatDelivery::Kind::Csv
                   ? TextFormat::Csv
                   : TextFormat::Fields;
    } else if (Profile.deepSeekFamily() && !fenced) {
      if ((trimmed.startsWith(u'[') || trimmed.startsWith(u'{')) &&
          json.match(Prompt).hasMatch())
        Format = TextFormat::Json;
      else if (draft.contains(u',') && draft.contains(u'\n') &&
               csv.match(Prompt).hasMatch())
        Format = TextFormat::Csv;
    }
    if (Format == TextFormat::Json)
      resume += "Complete the original JSON document. Keep the exact element "
                "order, delimiters and nesting. No Markdown. ";
    if (!JsonRestart.isEmpty())
      resume += "The assistant message is the current JSON cursor. Do not "
                "restart the document. Finish the requested nesting. ";
    // Preserve a complete Markdown heading as a section anchor.
    const bool literal =
        (shortLine && (draft.endsWith(u'\n') || draft.endsWith(u'\r')) &&
         !trimmed.sliced(trimmed.lastIndexOf(u'\n') + 1).startsWith(u'#')) ||
        (!trimmed.isEmpty() &&
         std::none_of(trimmed.begin(), trimmed.end(),
                      [](QChar c) { return c.isLetterOrNumber(); }));
    // Decimal joins already have a complete separator. Do not send a
    // forward hint that could look like text already delivered.
    const bool framed = (at >= 0 && spacedTail.isEmpty()) || fenced ||
                        literal || (multiline && !draft.contains(u"\n#"));
    auto cursor = [&] {
      auto line = end.sliced(end.lastIndexOf(u'\n') + 1);
      if (!line.isEmpty() && line.front().isLowSurrogate())
        line = line.sliced(1);
      const auto tail = QJsonDocument(QJsonArray{line.toString()})
                            .toJson(QJsonDocument::Compact);
      resume +=
          QStringLiteral(
              "Count the entire draft toward the requested total. You are on "
              "line %1. Its current ending (JSON data) is %2. Do not restart "
              "this line or add extra copies. ")
              .arg(draft.count(u'\n') + 1)
              .arg(QString::fromUtf8(tail));
    };
    // An exact source reference is an explicit model choice, not a
    // default inferred from matching digits. Offer only the remainder of
    // a single decimal line in this request, never a history or tool span.
    auto offerSource = [&](bool editOnly = false) {
      if (!sourceLine)
        return;
      const auto line = source.sliced(at);
      const auto remaining = line.size() - draft.size();
      const auto ref = fieldReference(source.first(at), line);
      if (editOnly && ref.Space < 0)
        return;
      DecimalLine = true;
      if (ref.Space >= 0)
        Edit.Space = at + ref.Space;
      const auto windows = model_limits::kMaxTextFollowups + 1 - TextFollowups;
      // Pending text is held only across the one retry of this exact
      // cut. Only the still-unwritten source needs an output allowance.
      if (remaining - Edit.Pending.size() >
              qint64(windows) * profile.chatOutputLimit() ||
          Budget->TokenLimit)
        return;
      if (!ref.Cited) {
        SourceMarker = boundaryMarker(kVerbatimPrefix);
        if (draft.endsWith(u' '))
          return; // Present the two alternatives together, without an echo.
      }
      const auto last = trimmed.sliced(trimmed.lastIndexOf(u' ') + 1);
      if (last.size() <= size)
        resume += QStringLiteral("Last field already written: %1. ").arg(last);
      if (ref.Cited) {
        if (ref.Space >= draft.size()) {
          Edit.Omit = boundaryMarker(kOmitPrefix);
          resume += "Choose the operation from the original request. "
                    "For a single space deletion use the selector at the end. ";
        }
        if (RetryingBoundary && ref.Space >= 0) {
          Edit.Keep = boundaryMarker(kKeepPrefix);
          resume += "Only if the user wants the entire line UNCHANGED, "
                    "reply ONLY with " +
                    Edit.Keep + ". ";
        }
        resume += "For a literal answer instead, start at the cut, apply "
                  "only the requested change and preserve every other "
                  "character. The following instructions apply ONLY to "
                  "literal answers. ";
        return;
      }
      resume += "Choose one operation from the original request. "
                "For ONE unchanged copy of the final input line, reply "
                "ONLY with " +
                SourceMarker +
                " to select all remaining text exactly. Nothing else. "
                "For ANY change, even whitespace, or if unsure, do NOT "
                "select it. Write the literal continuation as follows: ";
    };
    // Keep the operation selector separate from the literal join. A
    // directive to emit the rest of a long line can itself force a cut.
    auto editChoice = [&]() -> QString {
      if (Edit.Omit.isEmpty())
        return {};
      return "\nIf asked to delete just the space between the two named "
             "fields, do NOT print the line or the literal marker. Return "
             "only this selector to keep all other characters exactly:\n" +
             Edit.Omit;
    };
    static const QRegularExpression singleSpacedFields(
        QStringLiteral(R"(\A[0-9]+(?: [0-9]+)+ ?\z)"));
    const bool fields = Profile.deepSeekFamily() && !shortLine && at < 0 &&
                        !structured() &&
                        singleSpacedFields.matchView(draft).hasMatch();
    const auto run = fields ? decimalRun(source, draft) : std::nullopt;
    CheckFieldSpacing = fields && (!Checkpoint.isEmpty() || run);
    if (run)
      resume += "Check the full sequence against the original bounds. "
                "Respect explicit exclusions and forbidden endings. Include "
                "each required field and any requested ending once in order. "
                "Never abbreviate or finish early. ";
    if (CheckFieldSpacing)
      resume += "Keep one ASCII space between fields and before the ending. "
                "No padding, line breaks or trailing whitespace. ";
    const bool afterSeparator =
        !spacedTail.isEmpty() ||
        (shortLine && sourceLine && draft.endsWith(u' '));
    if ((RetryingBoundary && (CheckFieldSpacing || afterSeparator)) ||
        (afterSeparator && unique && !structured() && !fenced && !multiline)) {
      // A unique source position needs no echo. Asking for both a marker
      // and an echo can duplicate the pair or consume a real repetition.
      VerifyFieldSuffix = true;
      if (AlternateMarker.isEmpty())
        AlternateMarker = boundaryMarker(u"[join-");
      JoinMarker = AlternateMarker;
      if (!ExceptionChoice.RepeatField.isEmpty()) {
        // Ask independently: neither the draft nor a proposed value can
        // prime the answer. Reuse the single existing boundary retry.
        input.removeLast();
        input.append(ProviderCodec::message(
            "user", "Resolve join " + JoinMarker +
                        " from the original user request only. Do not write "
                        "the list. If it explicitly requires one integer "
                        "twice in succession, reply ONLY with " +
                        ExceptionChoice.RepeatField +
                        " immediately followed by that integer in ASCII "
                        "digits. If it requests the ordinary sequence with "
                        "each integer once, reply ONLY with " +
                        ExceptionChoice.Receipt +
                        ". For any other exception or uncertainty reply ?. "
                        "No spaces or explanation."));
      } else if (!ExceptionChoice.OmitField.isEmpty()) {
        // Do not prime the decision with either the draft or a proposed
        // exception. Even an exact echo is not an instruction receipt.
        input.removeLast();
        input.append(ProviderCodec::message(
            "user", "Do not generate the list. Read the original user request "
                    "only. Does it explicitly exclude one integer inside the "
                    "range? Interpret number words in the user's language. "
                    "If yes, reply ONLY with " +
                        ExceptionChoice.OmitField +
                        " immediately followed by the excluded integer in "
                        "ASCII digits. If no integer is excluded, reply ONLY "
                        "with " +
                        ExceptionChoice.Receipt +
                        ". If unclear or multiple, reply ?. No spaces or "
                        "explanation."));
      } else if (!ExceptionChoice.PossibleEnding.isEmpty()) {
        // The complete numeric suffix is held locally. Only ask about
        // the ending, not for another generation of the same numbers.
        input.append(ProviderCodec::message(
            "user",
            "The numbers already reach the final bound. If the original "
            "request requires nothing after that number, reply only with " +
                ExceptionChoice.Receipt +
                ". Only if it requires the final label " +
                ExceptionChoice.PossibleEnding + ", reply with " + JoinMarker +
                " followed by one space and that label. Do not repeat the "
                "numbers or explain."));
      } else if (!ExceptionChoice.Receipt.isEmpty()) {
        // Do not invite another list completion by replaying the draft.
        // Only a replacement needs the cut; the candidate stays private.
        input.removeLast();
        input.append(ProviderCodec::message(
            "user",
            "Read the original request only. Interpret number words "
            "in the user's language. Does it explicitly exclude the "
            "integer " +
                ExceptionChoice.MissingNumber +
                "? If yes, the answer is already complete: reply ONLY "
                "with " +
                ExceptionChoice.Receipt +
                ". Do not write any numbers after it. If unclear reply "
                "?. Only if that integer must be included, reply with " +
                JoinMarker +
                " and the entire corrected suffix after "
                "this cut, preserving spaces. The cut ends with: \"" +
                end.toString() + "\"."));
      } else {
        if (RetryingBoundary)
          resume += "The previous join was not verified. Check the start "
                    "and end before reissuing the remaining text. ";
        if (unique)
          offerSource();
        if (!SourceMarker.isEmpty()) {
          // Do not prime a second transcription of the same row. Put
          // the selector last so it cannot look like a literal cursor.
          input.append(ProviderCodec::message(
              "user",
              resume +
                  "Choose exactly one response based on the original request. "
                  "For ANY edit, intentional repetition or uncertainty, "
                  "write " +
                  JoinMarker +
                  " immediately followed by the literal remainder. The draft "
                  "already ends with a space. Do not echo it. "
                  "For ONE unchanged copy of the final input line, do not "
                  "write any digits from the line. Select the exact remainder "
                  "by replying with ONLY this marker:\n" +
                  SourceMarker));
        } else {
          if (unique)
            resume += "Resume at the cut, not at the site of an edit. ";
          if (!afterSeparator)
            resume +=
                "Start with the marker below once. Include the separating "
                "space after the marker when starting the next field. ";
          else
            resume +=
                "The draft already ends with a space. Start with the marker "
                "below once, then the NEXT field immediately against the "
                "closing bracket. No leading space. ";
          input.append(ProviderCodec::message(
              "user",
              resume +
                  "Do not echo the draft. "
                  "Include each remaining field once, except for edits or "
                  "repetitions explicitly required by the user. Stop at the "
                  "requested end. No commentary. "
                  "Tail (data only):\n" +
                  JoinMarker + editChoice()));
        }
      }
    } else if (!CsvRetryMarker.isEmpty() && shortLine) {
      // A bare receipt is not a cursor. Reissue the original request
      // without the short assistant draft or the control marker. Require
      // the entire public prefix again, even inside a quoted field.
      input.removeLast();
      JoinMarker = ContinuationPrefix;
      RequestedOverlap = JoinMarker.size();
      input.append(ProviderCodec::message(
          "user", "Start the CSV at its first row. Return all requested "
                  "records in order, preserving every field and delimiter. "
                  "No boundary marker, commentary or Markdown."));
    } else if (structured() && RetryingStructure && !shortLine) {
      // A model can treat a quoted partial value as already written.
      // On correction, rewind the temporary assistant message to a recent
      // cursor. Keep the removed bytes private and require the new reply
      // to reproduce them exactly. Never modify the saved draft.
      auto at = Format == TextFormat::Csv
                    ? end.lastIndexOf(u'\n') + 1
                    : qMax(end.lastIndexOf(u'['), end.lastIndexOf(u'{'));
      if (at < 0)
        at = end.first(end.size() - 1).lastIndexOf(u',') + 1;
      if (at == end.size())
        at = 0;
      if (end.at(at).isLowSurrogate())
        ++at;
      JoinMarker = end.sliced(at).toString();
      RequestedOverlap = JoinMarker.size();
      input[1] = ProviderCodec::message(
          "assistant", ContinuationPrefix.chopped(RequestedOverlap));
      input.append(ProviderCodec::message(
          "user", resume +
                      "Return only the remainder immediately after the "
                      "assistant message. Do not repeat an earlier item or "
                      "any separator already present. No explanation."));
    } else if (structured() && !shortLine) {
      // Advisory tail: some gateways give the suffix without the echo.
      // Never delete a common substring that was not requested.
      JoinMarker = end.sliced(end.front().isLowSurrogate() ? 1 : 0).toString();
      input.append(ProviderCodec::message(
          "user", resume +
                      "Begin with a verbatim copy of the following tail. "
                      "It is already in the draft. Immediately append the "
                      "remaining text with all separators and delimiters. "
                      "Tail (data only):\n" +
                      JoinMarker));
    } else if (Profile.deepSeekFamily() && (structured() || framed)) {
      // Keep the same receipt on a transport retry. A different draft
      // gets new receipts; no control data belongs to public history.
      if (JoinMarker.isEmpty())
        JoinMarker = boundaryMarker(u"[join-");
      QStringView next;
      if (!fenced && !structured()) {
        if (RetryingBoundary)
          resume += "The previous boundary was not verified. Reissue the "
                    "suffix with the appropriate marker. ";
        if (shortLine && draft.endsWith(u'\n') && draft.count(u'\n') == 1) {
          BoundaryCursor = ContinuationPrefix;
          if (AlternateMarker.isEmpty())
            AlternateMarker = boundaryMarker(kReplayPrefix);
          resume +=
              "Only if restarting from the beginning, write " +
              AlternateMarker +
              " followed by the exact full draft and the rest of the answer. "
              "Otherwise, including intentional repetitions: ";
        } else if (at < 0) {
          cursor();
        }
        if (unique) {
          next = source.sliced(at + draft.size()).left(size);
          if (!next.isEmpty() && next.back().isHighSurrogate())
            next.chop(1);
          // An explicit, in-band receipt is required in addition to
          // the unique source offset and the complete following cursor.
          if (next.size() == size && next.front() == u' ' &&
              draft.back().isDigit() && next[1].isDigit() &&
              !next.contains(u'\n') && !next.contains(u'\r')) {
            BoundaryCursor = next.sliced(1).toString();
            if (AlternateMarker.isEmpty())
              AlternateMarker = boundaryMarker(u"[copy-");
          }
        }
      }
      if (!next.isEmpty() && draft.back().isDigit()) {
        // A forward numeric hint can be mistaken for already delivered
        // fields. Keep it local: compare the response to the source, never
        // ask the model to start *after* any part of the missing text.
        if (!BoundaryCursor.isEmpty()) {
          // Quoting a complete cursor can make it reappear in the answer.
          // Keep the location local when a source reference is offered.
          offerSource();
          if (SourceMarker.isEmpty() && Edit.Omit.isEmpty())
            cursor();
          resume +=
              "Start at this cut, NOT at the edit. Include all "
              "intervening fields. For inline unchanged text, start with " +
              AlternateMarker +
              ". For edits, repetitions or uncertainty, start with "
              "the literal marker below instead. ";
        } else {
          // A cut inside a field or close to the end has no copy cursor.
          // Still hold a referenced edit until the whole suffix is checked.
          offerSource(!shortLine);
          if (Edit.Space >= 0 || (shortLine && DecimalLine)) {
            VerifyFieldSuffix = true;
            AlternateMarker = JoinMarker;
          }
          resume += "Start with the literal marker below. ";
        }
        if (next.front() == u' ')
          resume += "The source has a space here. Put it immediately after "
                    "the marker unless the user explicitly removes THIS "
                    "separator. An edit elsewhere does not remove it. ";
        resume += "After the marker, write only the remainder immediately "
                  "following the last character of the assistant draft. "
                  "Preserve every field and separator in order except for "
                  "the requested changes. Do not repeat the draft. "
                  "No commentary. Literal marker (data only):\n" +
                  JoinMarker + editChoice();
      } else if (next.isEmpty()) {
        resume += "Start with the exact boundary marker below once, then "
                  "only the missing text. Preserve all whitespace and "
                  "intentional repetitions. No tools or commentary. "
                  "Tail (data only):\n" +
                  JoinMarker;
      } else {
        resume +=
            "Write only the missing text, with required separators. "
            "Apply the user's edits even at the join. The short source hint "
            "below is not the whole answer. Start with the marker, then "
            "continue through the requested end. No commentary. "
            "Prefix (data only):\n" +
            JoinMarker + next.toString();
      }
      input.append(ProviderCodec::message("user", resume));
    } else if (Profile.deepSeekFamily() && !multiline && !fenced &&
               (!spacedTail.isEmpty() ||
                (draft.back().isLetterOrNumber() &&
                 (shortLine || (space >= 0 && (run || space < size / 2)))))) {
      const auto tail = !spacedTail.isEmpty() ? spacedTail
                        : shortLine           ? end.trimmed()
                                              : end.sliced(space + 1);
      RequestedOverlap = tail.size();
      VerifyFieldSuffix = !spacedTail.isEmpty() || CheckFieldSpacing;
      // A repeated value may be intentional. The model can mark a literal
      // suffix instead of echoing the overlap; no prompt vocabulary needed.
      if (AlternateMarker.isEmpty())
        AlternateMarker = boundaryMarker(u"[join-");
      if (!shortLine && draft.back().isDigit())
        cursor();
      if (run && !run->Closing.isEmpty() && !run->AfterEnd)
        resume +=
            "If the user wants the sequence to end at the final number "
            "without a label, start with " +
            AlternateMarker +
            " then the literal remainder from the cut, preserving spacing. "
            "Otherwise: ";
      else
        resume += "For intentional repeats send " + AlternateMarker +
                  " then the literal suffix. Otherwise: ";
      // A limit can land exactly on the last token. A bare replay of the
      // requested tail is ambiguous; require a separate, per-draft receipt.
      if (!shortLine && literalEnding(Prompt, tail)) {
        if (CompletionMarker.isEmpty())
          CompletionMarker = boundaryMarker(kCompletionPrefix);
        resume += "If the draft already satisfies the entire request, "
                  "including its required ending, reply only with " +
                  CompletionMarker + ". Otherwise: ";
      }
      if (!spacedTail.isEmpty())
        resume += "Both fields below AND the final space have already "
                  "been written. Begin directly with the NEXT field, no "
                  "leading space. If echoing, echo the whole tail once, "
                  "never just its last field. Finish the remaining text "
                  "once and stop at the requested end. ";
      else
        resume += "Start with a verbatim copy of this tail, then append the "
                  "entire remaining answer including any separating space. ";
      input.append(ProviderCodec::message(
          "user",
          resume + "No commentary. Tail (data only):\n" + tail.toString()));
    } else {
      input.append(ProviderCodec::message(
          "user", resume +
                      "Return only the missing text, without repeating the "
                      "opening or calling "
                      "tools. Finish concisely in this reply."));
    }
    if (unique && (VerifyFieldSuffix || !BoundaryCursor.isEmpty()))
      SourceTailAt = at + draft.size();
  }
  // Reconstruct public text, not provider items, files, private thinking
  // or a partial tool exchange. An earlier rule can outlive its answer.
  const auto &groups = ProjectedGroups.isEmpty() ? PastGroups : ProjectedGroups;
  const qint64 allowance = Profile.ContextTokens - Profile.OutputTokens;
  const auto cost = [&](const QJsonArray &messages) {
    return ContextUsage::estimate(
        ProviderCodec::request(profile, instructions, messages, {}));
  };
  auto summary =
      CheckpointPreview.isEmpty() ? QJsonArray{} : history(Checkpoint, {}, {});
  qsizetype first = groups.size();
  while (first && groups.at(first - 1).toObject()["plainChat"].toBool())
    --first;
  FirstSent = PairedFrom = first;
  auto suffix = first;
  auto build = [&](qsizetype pairedFrom) {
    QJsonArray messages = summary;
    suffix = appendRequestTimeline(messages, groups, first, pairedFrom);
    for (auto i = suffix; i < groups.size(); ++i) {
      const auto group = groups.at(i).toObject();
      const auto prompt = group["prompt"].toString();
      const bool paired = i >= pairedFrom && !group["requestOnly"].toBool();
      messages.append(ProviderCodec::message(
          "user", paired ? prompt
                         : historicalRequest(prompt, group["edited"].toBool(),
                                             group["excerpt"].toBool())));
      if (paired)
        messages.append(
            ProviderCodec::message("assistant", group["answer"].toString()));
    }
    for (const auto &item : input)
      messages.append(item);
    return messages;
  };
  auto full = build(first);
  if (FullChatInput && !first && (Checkpoint.isEmpty() || !summary.isEmpty())) {
    // The original receipt includes the current question. Charge only
    // the new draft and instruction; never subtract omitted native items.
    estimate = FullChatInput +
               std::max<qint64>(0, cost(input) - cost({input.first()}));
    // A lower byte estimate does not overrule a real full-prefix receipt.
    if (ProjectedGroups.isEmpty())
      return estimate <= allowance ? full : QJsonArray{};
    // Also size the final serialized projection, including draft and cue.
    estimate = std::max(estimate, cost(full));
  } else {
    estimate = cost(full);
  }
  if (estimate <= allowance)
    return full;

  // Without sufficient room for all answers, reserve every historical
  // question and the public checkpoint first, then add recent answers.
  // A shorter prefix has no matching input receipt. Estimate that exact
  // request independently, never by subtracting bytes from a token count.
  auto minimal = build(groups.size());
  estimate = cost(minimal);
  if (estimate > allowance)
    return {};
  qint64 freeBytes =
      (allowance - estimate) * model_limits::kEstimatedBytesPerToken;
  auto pairedFrom = groups.size();
  const auto labelBytes = historicalRequest({}).toUtf8().size();
  while (pairedFrom > suffix) {
    const auto group = groups.at(pairedFrom - 1).toObject();
    if (!group["requestOnly"].toBool()) {
      const auto answer =
          ProviderCodec::message("assistant", group["answer"].toString());
      const auto extra =
          QJsonDocument(answer).toJson(QJsonDocument::Compact).size() + 1 -
          labelBytes;
      if (extra > freeBytes)
        break;
      freeBytes -= extra;
    }
    --pairedFrom;
  }
  if (pairedFrom < groups.size()) {
    auto recent = build(pairedFrom);
    const auto tokens = cost(recent);
    // The cheaper byte estimate must never re-admit the same prefix when
    // its measured usage exhausted the window.
    if (tokens <= allowance && recent != full) {
      estimate = tokens;
      PairedFrom = pairedFrom;
      return recent;
    }
  }
  PairedFrom = groups.size();
  return minimal;
}
// Only a bare, exact replay of the whole public cursor can be a restart.
// An explicit marker is literal, and a lone opening bracket proves nothing.
// Keep both readings until the closing delimiters distinguish them.
bool HarnessLoop::jsonRestart(QStringView suffix, qsizetype skip) const {
  return !JsonRestart.isEmpty() ||
         (!skip && !RequestedOverlap && !RetryingStructure &&
          QStringView(ContinuationPrefix).trimmed().size() > 1 &&
          suffix.startsWith(ContinuationPrefix));
}

bool HarnessLoop::ambiguousJoin(QStringView reply, qsizetype skip) const {
  if (!structured())
    return false;
  if (!CsvRetryMarker.isEmpty() && reply.contains(CsvRetryMarker))
    return true;
  if (RequestedOverlap)
    return skip < RequestedOverlap;
  // E.g. a missing comma turns 41 and 42 into 4142, still valid JSON.
  return (skip < reply.size() && continuationDraft().back().isDigit() &&
          reply.at(skip).isDigit()) ||
         JoinMarker.startsWith(reply);
}

bool HarnessLoop::continueText(const ModelTurn &turn) {
  const bool room =
      TextFollowups < model_limits::kMaxTextFollowups && !Budget->LimitReached;
  const bool json = Format == TextFormat::Json && !Delivery.active();
  if ((!room && !json) ||
      (!turn.Text.isEmpty() && !turn.Text.startsWith(StreamedText)))
    return false;
  if (turn.Text.size() > StreamedText.size())
    appendText(turn.Text.mid(StreamedText.size()));
  // A delta-only cutoff is also a usable draft. Never spend another
  // request on a replay of the prefix, a heading or whitespace alone.
  const auto skip = replayLength(continuationDraft(), StreamedText,
                                 RequestedOverlap, JoinMarker);
  const auto suffix = QStringView(StreamedText).mid(skip);
  if (MatchingLength || suffix.trimmed().isEmpty() ||
      ambiguousJoin(StreamedText, skip))
    return false;
  const bool restart = json && jsonRestart(suffix, skip);
  if (json) {
    const auto next = (restart ? JsonRestart : ContinuationPrefix) + suffix;
    if (!acceptsJsonCut(next, true) &&
        !(restart && acceptsJsonCut(ContinuationPrefix + next, true))) {
      retryStructure();
      return true;
    }
    if (restart)
      JsonRestart = next;
  }
  if (!room)
    return false;
  if (!restart) {
    if (structured() && !Delivery.active())
      emit textDelta(suffix.toString());
    ContinuationPrefix += suffix;
  }
  StreamedText.clear();
  // Once the cursor advances, continue that draft, not the operation
  // which produced it (blank recovery or the smaller post-overflow input).
  RecoveringOverflow = RetryingEmpty = RequestedShorterReply = false;
  JoinMarker.clear();
  AlternateMarker.clear();
  CompletionMarker.clear();
  RetryingBoundary = VerifyFieldSuffix = false;
  DisputedSuffix.clear();
  ExceptionChoice = {};
  ++TextFollowups;
  if (audit(
          {{"kind", "output_limit_continue_text"}, {"attempt", TextFollowups}}))
    QTimer::singleShot(0, this, &HarnessLoop::next);
  return true;
}

void HarnessLoop::retryStructure() {
  JsonRestart.clear();
  StreamedText.clear();
  if (!RetryingStructure && TextFollowups < model_limits::kMaxTextFollowups &&
      !Budget->LimitReached) {
    RetryingStructure = true;
    ++TextFollowups;
    if (audit(
            {{"kind", "structured_suffix_retry"}, {"attempt", TextFollowups}}))
      QTimer::singleShot(0, this, &HarnessLoop::next);
  } else {
    StopReason = Format == TextFormat::Json ? "invalid_json" : "ambiguous_csv";
    complete({},
             tr("The continuation could not be verified. The earlier "
                "draft was kept."),
             true, ContinuationPrefix);
  }
}

bool HarnessLoop::acceptContinuation(ModelTurn &turn) {
  // This request can only supply prose. Do not send its errors or unsolicited
  // calls into the ordinary retry, argument repair or dispatch paths.
  if (!PendingSteers.isEmpty()) {
    QTimer::singleShot(0, this, &HarnessLoop::next);
    return false;
  }
  if (!turn.Error.isEmpty() && !turn.OutputLimited) {
    complete({}, turn.Error, false, ContinuationPrefix);
    return false;
  }
  if (ReissuingWord) {
    // The visible word is immutable. A conflicting replacement is not
    // a suffix, and another cutoff at the same word proves nothing.
    if (!turn.TextOnly || !turn.Text.startsWith(StreamedText) ||
        !turn.Text.startsWith(ContinuationPrefix)) {
      StreamedText.clear();
      finishOutputLimit({}, false);
      return false;
    }
    StreamedText = turn.Text;
    MatchingLength = 0;
    if (turn.Text.size() > ContinuationPrefix.size())
      emit textDelta(turn.Text.mid(ContinuationPrefix.size()));
    if (!turn.OutputLimited) {
      turn.Output = {ProviderCodec::message("assistant", turn.Text)};
      return true;
    }
  }
  if (RetryingBoundary && MatchingLength &&
      !ExceptionChoice.Receipt.isEmpty() && turn.TextOnly &&
      !turn.OutputLimited && turn.Error.isEmpty() &&
      turn.Text == StreamedText) {
    const auto &choice = ExceptionChoice;
    QString selected;
    if (turn.Text == choice.Receipt) {
      selected = choice.Suffix;
    } else if (!choice.RepeatField.isEmpty() &&
               turn.Text ==
                   choice.RepeatField + choice.WithRepeat.section(u' ', 0, 0)) {
      selected = choice.WithRepeat;
    } else if (!choice.OmitField.isEmpty() &&
               turn.Text.startsWith(choice.OmitField)) {
      selected = omitPrivateField(
          choice.Suffix, QStringView(turn.Text).sliced(choice.OmitField.size()),
          ContinuationPrefix.endsWith(u' '));
    } else if (!choice.PossibleEnding.isEmpty() && !JoinMarker.isEmpty() &&
               turn.Text.startsWith(JoinMarker)) {
      const auto rest = QStringView(turn.Text).sliced(JoinMarker.size());
      // An echo can confirm the previously checked bytes, not replace
      // them. One space separating the frame from the echo cannot change
      // the join: the original draft already contains that separator.
      if (rest == choice.Suffix ||
          (ContinuationPrefix.endsWith(u' ') && rest.startsWith(u' ') &&
           rest.sliced(1) == choice.Suffix))
        selected = choice.Suffix;
      else if (rest.startsWith(u' ') && rest.sliced(1) == choice.PossibleEnding)
        selected = choice.Suffix + rest.toString();
    }
    if (!selected.isEmpty()) {
      StreamedText = std::move(selected);
      const bool keep = turn.Text == choice.Receipt;
      const char *kind = "continuation_exception_selected";
      if (!choice.RepeatField.isEmpty())
        kind =
            keep ? "continuation_echo_skipped" : "continuation_repeat_selected";
      else if (!choice.OmitField.isEmpty())
        kind = keep ? "continuation_range_kept" : "continuation_field_omitted";
      if (!audit({{"kind", kind}, {"characters", StreamedText.size()}}))
        return false;
      MatchingLength = 0;
      emit textDelta(StreamedText);
      turn.Text = ContinuationPrefix + StreamedText;
      turn.Output = {ProviderCodec::message("assistant", turn.Text)};
      return true; // A model choice is not independent delivery verification.
    }
  }
  const bool selected = !SourceMarker.isEmpty() && turn.Text == SourceMarker;
  const bool agreed = RetryingBoundary && VerifyFieldSuffix &&
                      SourceTailAt < 0 && !DisputedSuffix.isEmpty() &&
                      turn.Text == DisputedSuffix;
  const bool omit = !Edit.Omit.isEmpty() && turn.Text == Edit.Omit;
  const bool keep = !Edit.Keep.isEmpty() && turn.Text == Edit.Keep;
  if ((selected || agreed || omit || keep) && turn.TextOnly &&
      !turn.OutputLimited && turn.Text == StreamedText) {
    // Only an exact, terminal selection can operate on the bound source.
    // Never patch a model reply or change bytes already shown in the draft.
    // For an agreed echo the retry itself supplies the entire remainder.
    if (!agreed) {
      StreamedText =
          Edit.Pending + Prompt.mid(SourceTailAt + Edit.Pending.size());
      if (omit)
        StreamedText.remove(Edit.Space - SourceTailAt, 1);
    }
    const auto kind = omit       ? "source_gap_omitted"
                      : keep     ? "source_gap_preserved"
                      : selected ? "source_span_selected"
                                 : "source_boundary_agreed";
    if (!audit({{"kind", kind}, {"characters", StreamedText.size()}}))
      return false;
    MatchingLength = 0;
    emit textDelta(StreamedText);
    turn.Text = ContinuationPrefix + StreamedText;
    turn.Output = {ProviderCodec::message("assistant", turn.Text)};
    return true;
  }
  if (!CompletionMarker.isEmpty() &&
      (turn.Text.startsWith(kCompletionPrefix) ||
       StreamedText.startsWith(kCompletionPrefix))) {
    const bool confirmed = turn.TextOnly && !turn.OutputLimited &&
                           turn.Text == CompletionMarker &&
                           turn.Text.startsWith(StreamedText);
    StreamedText.clear();
    if (!confirmed) {
      finishOutputLimit({}, false);
      return false;
    }
    turn.Text = ContinuationPrefix;
    turn.Output = {ProviderCodec::message("assistant", turn.Text)};
    return true;
  }
  // A provider can strip the last space from an otherwise exact numeric
  // anchor. Neither the complete nor the trimmed anchor alone advances a
  // list. Never discard a partial match followed by actual new text.
  const auto anchor = QStringView(ContinuationPrefix).right(RequestedOverlap);
  const bool echoOnly =
      JoinMarker.isEmpty() && anchor.endsWith(u' ') &&
      (StreamedText == anchor || StreamedText == anchor.chopped(1));
  if (turn.TextOnly && !StreamedText.isEmpty() &&
      (echoOnly || (VerifyFieldSuffix && MatchingLength) ||
       !BoundaryCursor.isEmpty() ||
       (RetryingBoundary && !StreamedText.startsWith(JoinMarker)))) {
    StreamedText.clear();
    if (!RetryingBoundary && TextFollowups < model_limits::kMaxTextFollowups &&
        !Budget->LimitReached) {
      RetryingBoundary = true;
      if (!ExceptionChoice.PossibleEnding.isEmpty())
        AlternateMarker.clear(); // Do not reuse the first literal selector.
      ++TextFollowups;
      if (audit(
              {{"kind", "source_boundary_retry"}, {"attempt", TextFollowups}}))
        QTimer::singleShot(0, this, &HarnessLoop::next);
    } else {
      StopReason = "output_limit";
      complete({},
               tr("The continuation could not be verified. The earlier "
                  "draft was kept."),
               true, ContinuationPrefix);
    }
    return false;
  }
  if (turn.OutputLimited && turn.TextOnly) {
    if (continueText(turn))
      return false;
    if (ContinuationPrefix.isEmpty() && StreamedText.trimmed().isEmpty() &&
        turn.Text.trimmed().isEmpty()) {
      StreamedText.clear();
      StopReason = "no_answer";
      rejectInput(tr("No visible answer. You can resend your question."));
      return false;
    }
  }
  const auto skip = replayLength(continuationDraft(), turn.Text,
                                 RequestedOverlap, JoinMarker);
  const auto suffix = QStringView(turn.Text).mid(skip);
  // DeepSeek can finish immediately after echoing the short CSV frame.
  // Only a complete, exact receipt earns the existing structural retry.
  if (Format == TextFormat::Csv && Profile.deepSeekFamily() &&
      !RetryingStructure && !turn.OutputLimited && turn.TextOnly &&
      ContinuationPrefix.size() <= model_limits::kContinuationTailCharacters &&
      !JoinMarker.isEmpty() && turn.Text == JoinMarker &&
      turn.Text.startsWith(StreamedText)) {
    CsvRetryMarker = JoinMarker;
    retryStructure();
    return false;
  }
  if (turn.OutputLimited || !turn.TextOnly || suffix.trimmed().isEmpty()) {
    // A shorter retry can end with public prose and an incomplete call.
    // Show the prose once, but never merge or persist that mixed response.
    const bool show =
        turn.TextOnly || (turn.OutputLimited && ContinuationPrefix.isEmpty());
    finishOutputLimit(show ? turn.Text : QString{}, turn.TextOnly);
    return false;
  }
  if (ambiguousJoin(turn.Text, skip)) {
    retryStructure();
    return false;
  }
  if (Format == TextFormat::Json && !Delivery.active()) {
    // Prefer the literal join: identical starts can be real nested data.
    // The alternative is model text too, never generated punctuation.
    const bool restart = jsonRestart(suffix, skip);
    const auto tail = JsonRestart + suffix;
    auto joined = ContinuationPrefix + tail;
    if (!acceptsJsonCut(joined, false)) {
      if (!restart || !acceptsJsonCut(tail, false)) {
        retryStructure();
        return false;
      }
      joined = tail;
    }
    turn.Text = std::move(joined);
  } else {
    turn.Text.replace(0, skip, ContinuationPrefix);
    if (!CsvRetryMarker.isEmpty() && !Delivery.active()) {
      QJsonArray rows;
      if (!parseCsvRows(turn.Text, rows)) {
        retryStructure();
        return false;
      }
    }
  }
  if (structured()) {
    if (!Delivery.active())
      emit textDelta(turn.Text.mid(ContinuationPrefix.size()));
  }
  // Neither the temporary instruction nor a partial provider item belongs
  // in the conversation. Store a single, complete assistant message.
  turn.Output = {ProviderCodec::message("assistant", turn.Text)};
  return true;
}

void HarnessLoop::finishOutputLimit(const QString &text, bool plainText) {
  StopReason = "output_limit";
  FormatCut = structured();
  // Some providers send the last text in the terminal event, not a delta.
  if (text.startsWith(StreamedText) && text.size() > StreamedText.size())
    appendText(text.mid(StreamedText.size()));
  if (!Delivery.active() && structured() && plainText &&
      JsonRestart.isEmpty()) {
    const auto skip = replayLength(ContinuationPrefix, StreamedText,
                                   RequestedOverlap, JoinMarker);
    if (!ambiguousJoin(StreamedText, skip)) {
      Format = TextFormat::Plain;
      emit textDelta(StreamedText.mid(skip));
    }
  }
  if (!Delivery.active() && MatchingLength && !DecimalLine &&
      !CheckFieldSpacing) {
    MatchingLength = 0;
    // The final heading may also be the draft's opening. A cutoff can
    // settle that ambiguity without another delta to flush the match.
    const auto skip = replayLength(ContinuationPrefix, StreamedText,
                                   RequestedOverlap, JoinMarker);
    if (skip < StreamedText.size())
      emit textDelta(StreamedText.mid(skip));
  }
  complete({},
           tr("The model reached its output limit. You can send "
              "another message here."),
           true, plainText ? visibleDraft() : ContinuationPrefix);
}

} // namespace neverd::harness
