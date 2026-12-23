import QtQuick
import NeverD.Harness

// Short references are for reading only. Both the target and the accessible
// description always use the complete ID, even when the first eight match.
Flow {
    id: links
    required property var ids
    required property string caption
    signal requested(string evidenceId)

    visible: ids.length > 0
    spacing: Theme.spaceTiny
    readonly property var labels: {
        const short = ids.map(id => id.slice(0, 8))
        if (new Set(short).size === ids.length) return short
        const ends = ids.map(id => id.length <= 13 ? id : id.slice(0, 8) + "…" + id.slice(-4))
        return new Set(ends).size === ids.length ? ends : ids
    }

    Repeater {
        model: links.ids
        ActionButton {
            required property int index
            required property string modelData
            width: Math.min(implicitWidth, links.width)
            glyph: "link"
            glyphSize: Theme.iconSize - 2
            glyphColor: Theme.workbenchInk
            quiet: true
            wrapLabel: true
            font.pointSize: Theme.smallPointSize
            text: links.caption.arg(links.labels[index])
            hint: links.caption.arg(modelData)
            onClicked: links.requested(modelData)
        }
    }
}
