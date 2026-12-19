import QtQuick

// A mouse detent may include a tiny pixel hint. A trackpad already
// includes acceleration and momentum. Use one delta, not both.
WheelHandler {
    required property real step
    signal scroll(real distance, bool precise)

    target: null
    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
    acceptedModifiers: Qt.NoModifier
    onWheel: event => {
        const pixels = event.pixelDelta.y
        const angle = event.angleDelta.y
        const precise = pixels && (!angle || event.phase !== Qt.NoScrollPhase
                                    || event.device.type === PointerDevice.TouchPad)
        const distance = precise ? -pixels : -angle / 120 * step
        if (!distance) return
        event.accepted = true
        scroll(distance, !!precise)
    }
}
