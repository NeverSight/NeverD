import QtQuick

// For fixed-height option lists and long settings forms. A precise wheel
// already carries its own acceleration and momentum: never animate it twice.
VerticalWheel {
    id: wheel
    required property Flickable viewport
    readonly property bool scrolling: active || glide.running

    function stop() { glide.stop() }
    // Accumulate partial notches against the pending target. On reversal
    // discard queued travel and start at the frame the user can see.
    onScroll: (distance, precise) => {
        const view = viewport
        const extend = !precise && glide.running && (glide.to - view.contentY) * distance > 0
        const start = extend ? glide.to : view.contentY
        glide.stop()
        view.cancelFlick()
        const end = view.originY + Math.max(0, view.contentHeight - view.height)
        const dest = Math.max(view.originY, Math.min(end, start + distance))
        if (precise) view.contentY = dest
        else if (view.contentY !== dest) {
            glide.to = dest
            glide.start()
        }
    }
    readonly property NumberAnimation glide: NumberAnimation {
        target: wheel.viewport
        property: "contentY"
        duration: 90
        easing.type: Easing.OutCubic
    }
}
