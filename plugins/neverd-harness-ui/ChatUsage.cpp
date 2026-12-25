//===- ChatUsage.cpp - Workbench token and request meter ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Display the current chat's context and request totals.
//===----------------------------------------------------------------------===//

#include "ChatUsage.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>

namespace neverd::gui::pluginui {
QString chatDuration(qint64 ms) {
  if (ms < 0)
    return QStringLiteral("—");
  if (ms < 1000)
    return QLocale().toString(ms) + " ms";
  const auto seconds = ms / 1000;
  QString text;
  if (seconds >= 3600)
    text += QString::number(seconds / 3600) + "h ";
  if (seconds >= 60)
    text += QString::number(seconds / 60 % 60) + "m ";
  return text + QString::number(seconds % 60) + "s";
}

QString effortLabel(const QString &level) {
  if (level == "default")
    return QCoreApplication::translate("TurnUsageLabel", "Provider default");
  if (level == "off" || level == "none")
    return QCoreApplication::translate("ModelSettings", "Off");
  if (level == "low")
    return QCoreApplication::translate("ModelSettings", "Low");
  if (level == "medium")
    return QCoreApplication::translate("ModelSettings", "Medium");
  if (level == "high")
    return QCoreApplication::translate("ModelSettings", "High");
  if (level == "xhigh")
    return QCoreApplication::translate("ModelSettings", "Extra high");
  if (level == "max")
    return QCoreApplication::translate("ModelSettings", "Maximum");
  return QCoreApplication::translate("ReasoningChoice", "Auto");
}

namespace {
QString effortReason(const QString &reason, const QString &level) {
  if (reason == "judge")
    return level == "low"
               ? QCoreApplication::translate(
                     "TurnUsageLabel", "Model assessment: mechanical task")
           : level == "high"
               ? QCoreApplication::translate("TurnUsageLabel",
                                             "Model assessment: complex task")
               : QCoreApplication::translate(
                     "TurnUsageLabel", "Model assessment: routine reasoning");
  static constexpr struct {
    const char *Reason;
    const char *Label;
  } reasons[] = {
      {"manual", QT_TRANSLATE_NOOP("TurnUsageLabel", "Manual selection")},
      {"steer", QT_TRANSLATE_NOOP("TurnUsageLabel", "Revising current draft")},
      {"recovery", QT_TRANSLATE_NOOP("TurnUsageLabel", "Reply recovery")},
      {"short", QT_TRANSLATE_NOOP("TurnUsageLabel", "Short opening message")},
      {"direct",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Direct text transformation")},
      {"deep", QT_TRANSLATE_NOOP("TurnUsageLabel",
                                 "Explicit request for deep reasoning")},
      {"fallback",
       QT_TRANSLATE_NOOP("TurnUsageLabel",
                         "No valid assessment; using local fallback")},
      {"history",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Historical task feedback")},
      {"chat",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Conversation or longer request")},
      {"complex",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Complex or multi-part question")},
      {"context",
       QT_TRANSLATE_NOOP("TurnUsageLabel",
                         "Follow-up to complex or summarized context")},
      {"analysis",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Analysis or structured task")},
      {"correction", QT_TRANSLATE_NOOP("TurnUsageLabel", "Correction needed")},
      {"read",
       QT_TRANSLATE_NOOP("TurnUsageLabel", "Explicit project file read")},
      {"tool", QT_TRANSLATE_NOOP("TurnUsageLabel", "One tool result")},
      {"tools", QT_TRANSLATE_NOOP("TurnUsageLabel", "Multiple tool results")},
      {"failure", QT_TRANSLATE_NOOP("TurnUsageLabel", "Tool failure")},
  };
  for (const auto &item : reasons)
    if (reason == QLatin1String(item.Reason))
      return QCoreApplication::translate("TurnUsageLabel", item.Label);
  return {};
}

QString decisionText(const QJsonObject &effort) {
  const auto level = effort.value("level").toString();
  const auto reason = effort.value("reason").toString();
  const auto explanation = effortReason(reason, level);
  if (level.isEmpty() || explanation.isEmpty())
    return {};
  auto label = effortLabel(level);
  if (reason != "manual" && reason != "recovery")
    label = effortLabel({}) + " → " + label;
  return QCoreApplication::translate("ReasoningChoice", "Effort: %1")
             .arg(label) +
         " · " + explanation;
}

QString counts(const QJsonObject &entry, const char *time) {
  const auto number = [&](const char *key) {
    const auto value = entry.value(key).toInteger(-1);
    if (value < 0)
      return QStringLiteral("—");
    QString result;
    if (entry.value("incomplete").toBool())
      result += "≥";
    if (entry.value("estimated").toBool())
      result += "≈";
    return result + QLocale().toString(value);
  };
  const auto ms = entry.value(time).toInteger(-1);
  const auto duration = chatDuration(ms);
  return QCoreApplication::translate("TurnUsageLabel",
                                     "%1 in / %2 out · %3 elapsed")
      .arg(number("input"), number("output"), duration);
}
} // namespace

QString turnUsageText(const QJsonObject &usage) {
  QStringList lines{counts(usage, "elapsedMs")};
  const auto effort = usage.value("effort").toObject();
  const auto first = decisionText(effort.value("first").toObject());
  if (!first.isEmpty())
    lines.append(
        QCoreApplication::translate("TurnUsageLabel", "First request: %1")
            .arg(first));
  if (const auto current = decisionText(effort); !current.isEmpty())
    lines.append(current);
  const auto cached = usage.value("cached").toInteger(-1);
  const auto input = usage.value("input").toInteger();
  if (cached >= 0 && cached <= input && input > 0) {
    const auto count = QLocale().toString(cached);
    if (usage.value("cacheIncomplete").toBool() ||
        usage.value("incomplete").toBool())
      lines.append(QCoreApplication::translate("TurnUsageLabel",
                                               "Cache hits %1 (partial)")
                       .arg(count));
    else {
      const auto percent = 100.0 * double(cached) / double(input);
      lines.append(
          QCoreApplication::translate("TurnUsageLabel", "Cache hits %1 (%2%)")
              .arg(count, QLocale().toString(percent, 'f',
                                             percent == int(percent) ? 0 : 1)));
    }
  }
  if (const auto reasoning = usage.value("reasoningTokens").toInteger();
      reasoning > 0)
    lines.append(
        QCoreApplication::translate("ContextMeter", "Reasoning tokens: %1")
            .arg(QLocale().toString(reasoning)));
  const auto phases = usage.value("phases").toObject();
  bool partial =
      usage.value("estimated").toBool() || usage.value("incomplete").toBool();
  const auto phase = [&](const char *name, const QString &title) {
    const auto item = phases.value(name).toObject();
    const auto requests = item.value("requests").toInteger();
    partial |=
        item.value("estimated").toBool() || item.value("incomplete").toBool();
    if (requests > 0)
      lines.append(title + " ×" + QLocale().toString(requests) + " · " +
                   counts(item, "ms"));
  };
  phase("judge", QCoreApplication::translate("TurnUsageLabel", "Effort check"));
  phase("answer", QCoreApplication::translate("TurnUsageLabel", "Answer"));
  phase("commentary",
        QCoreApplication::translate("TurnUsageLabel", "Brief replies"));
  phase("summary", QCoreApplication::translate("TurnUsageLabel", "Summary"));
  phase("retry", QCoreApplication::translate("TurnUsageLabel", "Retry"));
  if (partial)
    lines.append(QCoreApplication::translate(
        "TurnUsageLabel", "— unavailable · ≈ estimated · ≥ partial"));
  return lines.join('\n');
}

ChatUsage::ChatUsage(const AppearanceContext *appearance, QWidget *parent)
    : QToolButton(parent), Color(appearance), Menu(new QMenu(this)) {
  setObjectName("NeverDHarnessContextMeter");
  Menu->setObjectName("NeverDHarnessUsage");
  setAttribute(Qt::WA_MacShowFocusRect, false);
  setFixedSize(26, 28);
  setAvailable(false);
  hide();
}

void ChatUsage::setAvailable(bool available) {
  // An older CLI can supply the ring but not its details.
  setFocusPolicy(available ? Qt::StrongFocus : Qt::NoFocus);
  setCursor(available ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void ChatUsage::setUsage(qint64 tokens, qint64 limit) {
  Fraction =
      limit > 0 ? std::clamp(double(tokens) / double(limit), 0.0, 1.0) : 0;
  setVisible(limit > 0);
  update();
}

void ChatUsage::reset() {
  Menu->close();
  Menu->clear();
  hide();
}

void ChatUsage::showTotals(const QJsonObject &totals, QWidget *fallback) {
  // Saved chats need not have a measurement for the current model. In
  // that case the menu is still available from More, without a fake 0%.
  Menu->clear();
  auto *item = new QWidgetAction(Menu);
  auto *card = new QWidget;
  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(11, 8, 11, 9);
  layout->setSpacing(6);
  const auto line = [&](const char *name, const QString &text) {
    auto *label = new QLabel(card);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setText(text);
    layout->addWidget(label);
  };
  line("NeverDHarnessUsageTitle",
       QCoreApplication::translate("ContextMeter", "Chat usage"));
  if (isVisible())
    line("NeverDHarnessTokens",
         QCoreApplication::translate("ContextMeter", "Context") +
             QStringLiteral(" · ") + toolTip());
  if (totals.isEmpty() || totals["unavailable"].toBool()) {
    line("NeverDHarnessHint", QCoreApplication::translate(
                                  "ContextMeter", "Session usage unavailable"));
  } else {
    const auto number = [&](const char *key) {
      return QLocale().toString(totals[key].toInteger());
    };
    line("NeverDHarnessRequests",
         QCoreApplication::translate("ContextMeter",
                                     "Session requests: %1 · For titles: %2")
             .arg(number("requests"), number("titles")));
    if (totals.contains("input"))
      line("NeverDHarnessReported",
           QCoreApplication::translate("ContextMeter",
                                       "Reported: %1 in / %2 out")
               .arg(number("input"), number("output")));
    if (totals["unknown"].toInteger())
      line("NeverDHarnessHint",
           QCoreApplication::translate("ContextMeter", "Unknown usage: %1")
               .arg(number("unknown")));
  }
  item->setDefaultWidget(card);
  Menu->addAction(item);
  QWidget *anchor = isVisible() ? this : fallback;
  const auto size = Menu->sizeHint();
  const int x = isRightToLeft() ? 0 : anchor->width() - size.width();
  const int y = isVisible() ? -size.height() - 4 : anchor->height() + 4;
  Menu->popup(anchor->mapToGlobal(QPoint(x, y)));
}

void ChatUsage::paintEvent(QPaintEvent *) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  const bool focus =
      hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
  if (underMouse() || focus || Menu->isVisible()) {
    painter.setPen(focus || Color.highContrast() ? QPen(Color("SecondaryText"))
                                                 : Qt::NoPen);
    painter.setBrush(Color("ToolBarHover"));
    painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 7, 7);
  }
  painter.translate(width() / 2.0, height() / 2.0);
  const QRectF box(-7, -7, 14, 14);
  painter.setPen(QPen(Color.highContrast()
                          ? Color("Border")
                          : mix(Color("ChatInput"), Color("Text"), 0.32f),
                      2));
  painter.drawEllipse(box);
  painter.setPen(QPen(Color("Text"), 2, Qt::SolidLine, Qt::RoundCap));
  painter.drawArc(box, 90 * 16, -qRound(Fraction * 360 * 16));
}
} // namespace neverd::gui::pluginui
