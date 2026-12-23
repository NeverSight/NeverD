import QtQuick
import NeverD.Harness

// Mouse wheels get a short glide. A trackpad already carries acceleration
// and momentum; use its exact distance and never animate it twice.
VerticalWheel {
    id: wheel
    required property Flickable viewport
    property var outerWheel: null
    readonly property bool scrolling: active || glide.running
    readonly property bool gliding: glide.running
    readonly property bool smooth: Theme.motionAllowed
    onSmoothChanged: if (!smooth && glide.running) glide.complete()
    readonly property bool across: orientation === Qt.Horizontal
    enabled: across ? viewport.contentWidth > viewport.width
                    : !!outerWheel || viewport.contentHeight > viewport.height
    signal starting()
    signal settled()

    function stop() { glide.stop() }
    onScroll: (distance, precise) => advance(distance, precise)

    // Accumulate partial notches against the pending target. On reversal
    // discard queued travel and start at the frame the user can see.
    function advance(distance, precise) {
        const view = viewport
        const current = across ? view.contentX : view.contentY
        const extend = !precise && glide.running && (glide.to - current) * distance > 0
        const start = extend ? glide.to : current
        glide.stop()
        view.cancelFlick()
        const origin = across ? view.originX : view.originY
        const range = across ? view.contentWidth - view.width : view.contentHeight - view.height
        const dest = Math.max(origin, Math.min(origin + range, start + distance))
        // A nested TextArea consumes the event even at its boundary.
        // Hand only a *new* outward gesture to the containing form.
        if (outerWheel && dest === current) {
            outerWheel.advance(precise ? distance : distance / step * outerWheel.step, precise)
            return
        }
        if (outerWheel) outerWheel.stop()
        starting()
        if (precise || !smooth || current === dest) {
            view[glide.property] = dest
            settled()
        } else {
            // A burst faster than the paint rate must not restart at frame zero.
            view[glide.property] = current + (dest - current) / 3
            glide.to = dest
            glide.start()
        }
    }
    readonly property NumberAnimation glide: NumberAnimation {
        target: wheel.viewport
        property: wheel.across ? "contentX" : "contentY"
        duration: 90
        easing.type: Easing.OutCubic
        onFinished: wheel.settled()
    }
}
