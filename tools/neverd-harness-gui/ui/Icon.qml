import QtQuick
import QtQuick.Shapes
import "Codicons.js" as Codicons
import NeverD.Harness

Item {
    id: icon
    property string name: ""
    property color color: Theme.secondary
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
        // Codicons 0.0.36 supplies search and source-control on a 24-unit canvas.
        width: icon.name === "search" || icon.name === "git" ? 24 : 16
        height: width
        anchors.centerIn: parent
        scale: Math.min(icon.width, icon.height) / width
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            fillColor: icon.color
            strokeWidth: -1
            PathSvg { path: Codicons.paths[icon.name] || "" }
        }
    }
}
