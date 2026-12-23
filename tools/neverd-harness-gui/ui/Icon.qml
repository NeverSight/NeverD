import QtQuick
import QtQuick.Shapes
import "Codicons.js" as Codicons
import "Seti.js" as Seti
import NeverD.Harness

Item {
    id: icon
    property string name: ""
    property color color: Theme.secondary
    // File identity survives hover and selection. High contrast and disabled
    // controls still own their foreground, including inverted selections.
    readonly property var fileIcon: name.startsWith("_") ? Seti.icons[name] : null
    readonly property color paint: fileIcon && enabled && !Theme.highContrast ? Theme.fileInk(name) : color
    implicitWidth: 16
    implicitHeight: 16
    // Glyphs that point along the reading direction turn around in a
    // right-to-left layout.
    readonly property bool directional: name === "chevron_right" || name === "forward" || name === "back"
                                       || name === "reuse" || name === "subviews"
    transform: Scale {
        origin.x: icon.width / 2
        xScale: icon.directional && icon.LayoutMirroring.enabled ? -1 : 1
    }
    Shape {
        // Software Shapes can paint outside a scrolling form. Isolate only
        // glyphs crossing its edge, never the text or a whole form texture.
        readonly property Flickable formViewport: {
            if (!icon.visible || GraphicsInfo.api !== GraphicsInfo.Software) return null
            for (let node = icon.parent; node; node = node.parent) {
                const form = node as FormScrollView
                if (form) return form.contentItem as Flickable
            }
            return null
        }
        layer.enabled: formViewport !== null && Theme.clipsGlyph(icon, formViewport)

        // Keep each Codicon on its upstream viewBox.
        width: icon.name === "search" || icon.name === "git" || icon.name === "extensions" ? 24 : 16
        height: width
        anchors.centerIn: parent
        scale: Math.min(icon.width, icon.height) / width
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            fillColor: icon.paint
            fillRule: icon.fileIcon ? ShapePath.WindingFill : ShapePath.OddEvenFill
            strokeWidth: -1
            PathSvg { path: icon.fileIcon ? icon.fileIcon[0] : (Codicons.paths[icon.name] || "") }
        }
    }
}
