import QtQuick

// What the surfaces that vary by themselves (VariedSurface.qml) have to know of
// the view they are in, and it of them.
QtObject {
    // How many pixels the picture has across and down.
    property size pixels: Qt.size(0, 0)
    // How much larger than it is the scene is drawn (see shadowfit.h).
    property real larger: 1
    // How many such surfaces there are.
    property int varying: 0
}
