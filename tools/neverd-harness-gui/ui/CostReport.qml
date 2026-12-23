import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

SheetDialog {
    id: sheet
    property var backend: null
    property bool side: false
    property var report: ({})
    property double threshold: 0
    signal setThreshold(double amount)
    objectName: "costReport"
    parent: Overlay.overlay
    moveHandle: costTitle
    width: Math.min(610, parent ? parent.width - 32 : 610)
    height: Math.min(560, parent ? parent.height - 32 : 560)
    modal: true
    focus: true
    padding: Theme.dialogPadding
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    MarkdownDocument { id: clipboard }

    function inspect() {
        const fresh = backend.usageReport(side, {})
        if (fresh.active?.route !== report.active?.route) {
            hit.clear()
            miss.clear()
            output.clear()
            from.text = new Date().toISOString().slice(0, 10)
        }
        alarm.text = threshold ? String(threshold) : ""
        report = fresh
        open()
    }
    function refresh() {
        const priced = hit.text || miss.text || output.text
        const tariff = !priced ? {} : {route: report.active.route, from: from.text,
                                        hit: hit.text, miss: miss.text, output: output.text}
        const result = backend.usageReport(side, tariff)
        if (result.invalidTariff || !alarm.acceptableInput) {
            feedback.show(qsTr("Check the date, prices and alert threshold."), 4000)
            return
        }
        report = result
        setThreshold(Number(alarm.text))
    }
    function number(v) {
        return v === undefined ? "—" : Number(v).toLocaleString(Qt.locale(), "f", 0)
    }
    function total(row) {
        if (!row) return ""
        const usd = row.lowerUSD === undefined ? "—" : Number(row.lowerUSD).toLocaleString(Qt.locale(), "f", 8)
        return qsTr("Hit / miss / output: %1 / %2 / %3").arg(number(row.hit)).arg(number(row.miss)).arg(number(row.output))
            + "\n" + qsTr("USD ≥ %1 · Unknown cost: %2 of %3 requests").arg(usd).arg(number(row.unknown)).arg(number(row.requests))
    }

    component Detail: Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        font.pointSize: Theme.smallPointSize
        color: Theme.secondary
    }
    component Rate: Field {
        Layout.fillWidth: true
        Layout.minimumWidth: 40
        Accessible.name: placeholderText
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        validator: RegularExpressionValidator { regularExpression: /[0-9]+(\.[0-9]+)?/ }
    }
    ThemedToolTip { id: feedback; parent: refreshButton; delay: 0 }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        SheetHeading {
            id: costTitle
            Layout.fillWidth: true
            glyph: "dashboard"
            ink: Theme.resultInk
            padding: 0
            text: qsTranslate("ContextMeter", "Session costs and alerts")
        }
        Detail {
            id: route
            maximumLineCount: 2
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignLeft
            text: sheet.report.active ? sheet.report.active.provider + " · " + sheet.report.active.model
                : qsTranslate("ContextMeter", "Session usage unavailable")
            HoverHandler { id: routeHover }
            ThemedToolTip { visible: route.truncated && routeHover.hovered; text: route.text }
        }
        Detail {
            visible: !!sheet.report.active
            text: qsTr("USD per million tokens · Effective from (UTC) · Blank = unknown")
        }
        GridLayout {
            visible: !!sheet.report.active
            Layout.fillWidth: true
            uniformCellWidths: true
            columns: sheet.availableWidth >= 4 * from.implicitWidth + 3 * columnSpacing ? 4 : 2
            Field {
                id: from
                Layout.fillWidth: true
                implicitWidth: Math.max(118, Math.ceil(dateWidth.advanceWidth) + leftPadding + rightPadding)
                TextMetrics { id: dateWidth; font: from.font; text: "0000-00-00" }
                placeholderText: "YYYY-MM-DD"
                Accessible.name: placeholderText
            }
            Rate { id: hit; objectName: "rateHit"; placeholderText: qsTr("Hit") }
            Rate { id: miss; objectName: "rateMiss"; placeholderText: qsTr("Miss") }
            Rate { id: output; objectName: "rateOutput"; placeholderText: qsTr("Output") }
        }
        RowLayout {
            visible: !!sheet.report.active
            Layout.fillWidth: true
            Detail { id: alertText; text: qsTr("Alert at reported tokens in this chat (this window only)") }
            Field {
                id: alarm
                objectName: "tokenThreshold"
                placeholderText: qsTranslate("ModelSettings", "Off")
                Accessible.name: alertText.text
                Layout.preferredWidth: 112
                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,15}/ }
            }
            ActionButton {
                id: refreshButton
                objectName: "priceReceipts"
                glyph: "refresh"
                glyphSize: Theme.iconSize - 2
                text: qsTranslate("ReviewView", "Refresh")
                onClicked: sheet.refresh()
            }
        }
        Detail {
            objectName: "sessionPrice"
            Layout.topMargin: Theme.spaceTiny
            padding: Theme.spaceSmall
            background: Rectangle {
                radius: Theme.controlRadius
                color: Theme.detailPaper
                border.width: Theme.highContrast ? 1 : 0
                border.color: Theme.borderStrong
            }
            text: sheet.total(sheet.report.session)
            color: Theme.text
            visible: !!sheet.report.session
        }
        ScrollList {
            id: turns
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: Theme.spaceMedium
            model: sheet.report.turns || []
            Layout.topMargin: Theme.spaceTiny
            delegate: Column {
                id: entry
                required property var modelData
                required property int index
                width: turns.width - turns.bar.width
                transform: turns.rowInset
                spacing: Theme.spaceTiny
                Detail {
                    width: parent.width
                    horizontalAlignment: Text.AlignLeft
                    text: "#" + (entry.index + 1) + " · " + entry.modelData.utc
                    color: Theme.quiet
                }
                Detail {
                    width: parent.width
                    text: sheet.total(entry.modelData)
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            ActionButton {
                objectName: "copyUsageReport"
                glyph: "copy"
                glyphSize: Theme.iconSize - 2
                visible: !!sheet.report.session
                text: qsTranslate("ChatTranscript", "Copy") + " JSON"
                onClicked: {
                    clipboard.copyText(JSON.stringify(sheet.report, null, 2))
                    feedback.show(qsTranslate("ChatTranscript", "Copied"), 1500)
                }
            }
            Item { Layout.fillWidth: true }
            ActionButton { text: qsTranslate("WindowControl", "Close"); onClicked: sheet.close() }
        }
    }
}
