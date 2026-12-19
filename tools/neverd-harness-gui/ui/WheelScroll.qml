import QtQuick

// Mouse wheels get a short glide. A trackpad already carries acceleration
// and momentum; use its exact distance and never animate it twice.
VerticalWheel {
    id: wheel
    required property Flickable viewport
    property var outerWheel: null
    readonly property bool scrolling: active || glide.running
    readonly property bool gliding: glide.running
    enabled: !!outerWheel || viewport.contentHeight > viewport.height
    signal starting()
    signal settled()

    function stop() { glide.stop() }
    onScroll: (distance, precise) => advance(distance, precise)

    // Accumulate partial notches against the pending target. On reversal
    // discard queued travel and start at the frame the user can see.
    function advance(distance, precise) {
        const view = viewport
        const extend = !precise && glide.running && (glide.to - view.contentY) * distance > 0
        const start = extend ? glide.to : view.contentY
        glide.stop()
        view.cancelFlick()
        const end = view.originY + Math.max(0, view.contentHeight - view.height)
        const dest = Math.max(view.originY, Math.min(end, start + distance))
        // A nested TextArea consumes the event even at its boundary.
        // Hand only a *new* outward gesture to the containing form.
        if (outerWheel && dest === view.contentY) {
            outerWheel.advance(precise ? distance : distance / step * outerWheel.step, precise)
            return
        }
        if (outerWheel) outerWheel.stop()
        starting()
        if (precise || view.contentY === dest) {
            view.contentY = dest
            settled()
        } else {
            // A burst faster than the paint rate must not restart at frame zero.
            view.contentY += (dest - view.contentY) / 3
            glide.to = dest
            glide.start()
        }
    }
    readonly property NumberAnimation glide: NumberAnimation {
        target: wheel.viewport
        property: "contentY"
        duration: 90
        easing.type: Easing.OutCubic
        onFinished: wheel.settled()
    }
}
