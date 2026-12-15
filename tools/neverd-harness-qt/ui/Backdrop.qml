import QtQuick
import NeverD.Harness

// Flat window ground with rounded corners.
Rectangle {
    property real cornerRadius: 8
    radius: cornerRadius
    color: Theme.background
    antialiasing: true
}
