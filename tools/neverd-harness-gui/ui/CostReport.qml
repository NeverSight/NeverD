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
    property bool invalid: false
    property bool pending: false
    signal setThreshold(double amount)
    objectName: "costReport"
    parent: Overlay.overlay
    width: Math.min(640, parent ? parent.width - 32 : 640)
    height: Math.min(parent ? parent.height - 32 : 600, titleBar.implicitHeight
                     + (report.active ? Math.min(540, turns.headerItem.implicitHeight
                         + actions.implicitHeight + Theme.spaceMedium + Theme.spaceSmall
                         + (turns.count ? 260 : 0)) : unavailable.implicitHeight + Theme.dialogPadding))
    modal: true
    focus: true
    padding: 0
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetBar {
        id: titleBar
        glyph: "dashboard"
        ink: Theme.resultInk
        text: qsTranslate("ContextMeter", "Session costs and alerts")
        closeName: "closeCostReport"
        onDismissed: sheet.close()
    }
    MarkdownDocument { id: clipboard }
    Timer { id: copied; interval: 1500 }
    onClosed: {
        copied.stop()
        invalid = false
    }

    function inspect() {
        const fresh = backend.usageReport(side, {})
        const changed = fresh.active?.route !== report.active?.route
        report = fresh
        turns.headerItem.prepare(changed)
        open()
    }
    onOpened: {
        turns.positionViewAtBeginning()
        if (turns.visible) turns.forceActiveFocus(Qt.PopupFocusReason)
    }

    function edited() {
        invalid = false
        pending = true
        copied.stop()
    }
    function number(v) {
        return v === undefined ? "—" : Number(v).toLocaleString(Qt.locale(), "f", 0)
    }

    component Detail: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignLeft
        font.pointSize: Theme.smallPointSize
        color: Theme.secondary
    }

    // Keep the name with its value at every width, including after entry.
    component PriceField: ColumnLayout {
        id: box
        required property string caption
        required property string key
        property bool date: false
        property alias value: editor.text
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.alignment: Qt.AlignBottom
        spacing: Theme.spaceTiny
        FormLabel { objectName: box.key + "Label"; text: box.caption }
        Field {
            id: editor
            objectName: box.key
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            placeholderText: box.date ? "YYYY-MM-DD" : "—"
            Accessible.name: box.caption
            inputMethodHints: box.date ? Qt.ImhDate : Qt.ImhFormattedNumbersOnly
            validator: box.date ? null : amount
            RegularExpressionValidator { id: amount; regularExpression: /[0-9]+(\.[0-9]+)?/ }
            onTextEdited: sheet.edited()
            onActiveFocusChanged: if (activeFocus) turns.reveal(box)
        }
    }

    component Receipt: ColumnLayout {
        id: receipt
        required property var dataRow
        required property string caption
        property bool summary: false
        spacing: Theme.spaceTiny
        GridLayout {
            Layout.fillWidth: true
            columnSpacing: Theme.spaceSmall
            rowSpacing: Theme.spaceTiny
            columns: width >= caption.implicitWidth + charge.implicitWidth + columnSpacing ? 2 : 1
            Detail {
                id: caption
                text: receipt.caption
                font.pointSize: receipt.summary ? Theme.basePointSize : Theme.smallPointSize
                font.weight: receipt.summary ? Font.DemiBold : Font.Normal
                color: receipt.summary ? Theme.emphasis : Theme.secondary
            }
            Detail {
                id: charge
                objectName: receipt.summary ? "sessionPrice" : ""
                text: receipt.dataRow?.lowerUSD === undefined ? qsTr("Cost unknown")
                    : qsTr("USD ≥ %1").arg(Number(receipt.dataRow.lowerUSD).toLocaleString(Qt.locale(), "f", 8))
                font.pointSize: receipt.summary ? Theme.basePointSize : Theme.smallPointSize
                font.weight: receipt.summary ? Font.DemiBold : Font.Medium
                color: receipt.dataRow?.lowerUSD === undefined ? Theme.quiet : Theme.emphasis
                horizontalAlignment: parent.columns === 2 ? Text.AlignRight : Text.AlignLeft
            }
        }
        GridLayout {
            Layout.fillWidth: true
            columnSpacing: Theme.spaceSmall
            rowSpacing: Theme.spaceTiny
            columns: width >= counts.implicitWidth + requests.implicitWidth + columnSpacing ? 2 : 1
            Detail {
                id: counts
                text: qsTr("Hit / miss / output: %1 / %2 / %3")
                      .arg(sheet.number(receipt.dataRow?.hit)).arg(sheet.number(receipt.dataRow?.miss))
                      .arg(sheet.number(receipt.dataRow?.output))
            }
            Detail {
                id: requests
                text: receipt.dataRow?.unknown
                      ? qsTr("Unknown cost: %1 of %2 requests").arg(sheet.number(receipt.dataRow.unknown))
                            .arg(sheet.number(receipt.dataRow.requests))
                      : qsTr("Requests: %1").arg(sheet.number(receipt.dataRow?.requests))
                horizontalAlignment: parent.columns === 2 ? Text.AlignRight : Text.AlignLeft
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        // The form and footer are siblings of the receipt delegates. Page
        // keys can read the list from either without moving the Tab stop.
        Keys.onPressed: event => {
            if (!turns.visible || event.modifiers !== Qt.NoModifier) return
            const page = event.key === Qt.Key_PageDown ? 1 : event.key === Qt.Key_PageUp ? -1 : 0
            if (page) turns.scrollBy(page * Math.max(turns.height / 2, turns.height - Theme.rowHeight))
            else if (event.key === Qt.Key_Home || event.key === Qt.Key_End)
                turns.goToEdge(event.key === Qt.Key_End)
            else return
            event.accepted = true
        }
        Detail {
            id: unavailable
            objectName: "costUnavailable"
            visible: !sheet.report.active
            Layout.leftMargin: Theme.dialogPadding
            Layout.rightMargin: Theme.dialogPadding
            Layout.alignment: Qt.AlignTop
            text: qsTranslate("ContextMeter", "Session usage unavailable")
        }
        // A single list keeps every price and every receipt reachable on a
        // short screen without creating a second, nested scroll target.
        ScrollList {
            id: turns
            objectName: "costTurns"
            visible: !!sheet.report.active
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.leftMargin: Theme.dialogPadding
            Layout.rightMargin: Theme.dialogPadding - bar.width
            clip: true
            spacing: Theme.spaceMedium
            model: sheet.report.turns || []
            currentIndex: -1
            keyNavigationEnabled: false
            // Reflow changes the header height and thus the list's origin.
            // Keep the first field in view without pulling a reader back.
            property real lastOrigin: 0
            onOriginYChanged: {
                if (contentY <= lastOrigin + Theme.spaceTiny && !moving)
                    contentY = originY
                lastOrigin = originY
            }

            function goToEdge(last) {
                stopWheel()
                cancelFlick()
                if (last) {
                    // A wrapped, previously off-screen receipt can change the
                    // estimated extent as ListView creates the final delegates.
                    positionViewAtEnd()
                    if (!atYEnd) contentY = originY + Math.max(0, contentHeight - height)
                } else {
                    positionViewAtBeginning()
                }
            }
            function reveal(item) {
                const y = item.mapToItem(turns, 0, 0).y
                if (y >= 0 && y + item.height <= height) return
                const delta = y < 0 ? y - Theme.spaceTiny : y + item.height + Theme.spaceSmall - height
                scrollBy(delta)
            }
            function scrollBy(delta) {
                stopWheel()
                cancelFlick()
                contentY = originY + Math.max(0, Math.min(contentHeight - height, contentY - originY + delta))
            }

            header: ColumnLayout {
                width: Math.max(0, turns.width - turns.bar.width)
                transform: turns.rowInset
                spacing: Theme.spaceSmall
                property var accepted: ({})
                function prepare(changed) {
                    // An inspection starts with a fresh, unpriced report. Do
                    // not carry an invalid edit or a different model's rates.
                    if (changed) accepted = {}
                    from.value = accepted.from || new Date().toISOString().slice(0, 10)
                    hit.value = accepted.hit || ""
                    miss.value = accepted.miss || ""
                    output.value = accepted.output || ""
                    alarm.text = sheet.threshold ? String(sheet.threshold) : ""
                    sheet.pending = !!accepted.route
                }
                function refresh() {
                    const priced = hit.value || miss.value || output.value
                    const tariff = !priced ? {} : {route: sheet.report.active.route, from: from.value,
                                                   hit: hit.value, miss: miss.value, output: output.value}
                    const result = sheet.backend.usageReport(sheet.side, tariff)
                    sheet.invalid = result.invalidTariff || !alarm.acceptableInput
                    if (sheet.invalid) return
                    copied.stop()
                    accepted = tariff
                    sheet.pending = false
                    sheet.report = result
                    turns.positionViewAtBeginning()
                    sheet.setThreshold(Number(alarm.text))
                }

                Detail {
                    id: route
                    objectName: "costRoute"
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    text: sheet.report.active ? sheet.report.active.provider + " · " + sheet.report.active.model : ""
                    HoverHandler { id: routeHover }
                    ThemedToolTip { visible: route.truncated && routeHover.hovered; text: route.text }
                }
                Detail {
                    Layout.topMargin: Theme.spaceTiny
                    text: qsTr("USD per million tokens · Blank = unknown")
                }
                GridLayout {
                    Layout.fillWidth: true
                    uniformCellWidths: true
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: Theme.spaceSmall
                    readonly property int cell: Math.max(118, Math.ceil(dateWidth.advanceWidth) + 20)
                    TextMetrics { id: dateWidth; font: Theme.baseFont; text: "0000-00-00" }
                    columns: width >= 4 * cell + 3 * columnSpacing ? 4 : width >= 2 * cell + columnSpacing ? 2 : 1
                    PriceField { id: from; key: "rateDate"; date: true; caption: qsTr("From (UTC)") }
                    PriceField { id: hit; key: "rateHit"; caption: qsTr("Hit") }
                    PriceField { id: miss; key: "rateMiss"; caption: qsTr("Miss") }
                    PriceField { id: output; key: "rateOutput"; caption: qsTr("Output") }
                }
                GridLayout {
                    id: thresholdRow
                    Layout.fillWidth: true
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: Theme.spaceTiny
                    columns: width >= 2 * alarm.implicitWidth + columnSpacing ? 2 : 1
                    Detail { id: alertText; text: qsTr("Alert at reported tokens in this chat (this window only)") }
                    Field {
                        id: alarm
                        objectName: "tokenThreshold"
                        implicitWidth: 136
                        Layout.fillWidth: thresholdRow.columns === 1
                        placeholderText: qsTranslate("ModelSettings", "Off")
                        Accessible.name: alertText.text
                        validator: RegularExpressionValidator { regularExpression: /[0-9]{0,15}/ }
                        onActiveFocusChanged: if (activeFocus) turns.reveal(thresholdRow)
                        onTextEdited: sheet.edited()
                    }
                }
                Pane {
                    Layout.fillWidth: true
                    Layout.topMargin: Theme.spaceTiny
                    Layout.bottomMargin: turns.count ? Theme.spaceMedium : 0
                    visible: !!sheet.report.session
                    padding: Theme.spaceSmall
                    background: Rectangle {
                        radius: Theme.controlRadius
                        color: Theme.detailPaper
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: Theme.borderStrong
                    }
                    contentItem: Receipt {
                        caption: qsTr("Session total")
                        summary: true
                        dataRow: sheet.report.session
                    }
                }
            }
            delegate: Receipt {
                required property var modelData
                required property int index
                objectName: "costTurn" + (index + 1)
                width: Math.max(0, turns.width - turns.bar.width)
                transform: turns.rowInset
                dataRow: modelData
                caption: "#" + (index + 1) + " · " + modelData.utc.replace(
                             /^(\d{4}-\d\d-\d\d)T(\d\d:\d\d:\d\d)(?:\.\d+)?Z$/, "$1  $2 UTC")
            }
        }
        ColumnLayout {
            id: actions
            visible: !!sheet.report.active
            Layout.fillWidth: true
            Layout.leftMargin: Theme.dialogPadding
            Layout.rightMargin: Theme.dialogPadding
            Layout.bottomMargin: Theme.spaceMedium
            spacing: Theme.spaceTiny
            Detail {
                objectName: sheet.invalid ? "costError" : "costPending"
                visible: sheet.invalid || sheet.pending
                text: sheet.invalid ? qsTr("Check the date, prices and alert threshold.")
                                    : qsTr("Refresh to apply changes.")
                color: sheet.invalid ? Theme.error : Theme.secondary
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                ActionButton {
                    wrapLabel: true
                    objectName: "copyUsageReport"
                    glyph: copied.running ? "check" : "copy"
                    glyphColor: copied.running && !Theme.highContrast ? Theme.resultInk : Theme.secondary
                    glyphSize: Theme.iconSize - 2
                    visible: !!sheet.report.session
                    text: qsTranslate("ChatTranscript", "Copy") + " JSON"
                    hint: copied.running ? qsTranslate("ChatTranscript", "Copied") : ""
                    onClicked: {
                        clipboard.copyText(JSON.stringify(sheet.report, null, 2))
                        copied.restart()
                    }
                }
                Item { Layout.fillWidth: true }
                ActionButton {
                    wrapLabel: true
                    objectName: "priceReceipts"
                    glyph: "refresh"
                    glyphSize: Theme.iconSize - 2
                    text: qsTranslate("ReviewView", "Refresh")
                    onClicked: turns.headerItem.refresh()
                }
            }
        }
    }
}
