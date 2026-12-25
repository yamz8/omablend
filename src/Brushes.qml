import QtQuick

// The brushes of sculpt mode as the window shows them: the key each is on, what
// it is called and what it does. The names are the ones `omablend edit` knows.
QtObject {
    readonly property var list: [
        { brush: "draw", key: "X", name: qsTr("Draw"), tip: qsTr("Raise the surface") },
        { brush: "inflate", key: "I", name: qsTr("Inflate"), tip: qsTr("Swell it outwards") },
        { brush: "crease", key: "Shift+C", name: qsTr("Crease"), tip: qsTr("Draw a sharp ridge") },
        { brush: "grab", key: "G", name: qsTr("Grab"), tip: qsTr("Pull a piece along") },
        { brush: "smooth", key: "S", name: qsTr("Smooth out"), tip: qsTr("Smooth it out") },
        { brush: "flatten", key: "Shift+T", name: qsTr("Flatten"), tip: qsTr("Press it flat") },
        { brush: "pinch", key: "P", name: qsTr("Pinch"), tip: qsTr("Draw it together") },
        { brush: "rough", key: "R", name: qsTr("Rough"), tip: qsTr("Roughen it, as stone") },
        { brush: "mask", key: "M", name: qsTr("Mask"), tip: qsTr("Hold it still for the other brushes") }
    ]
    function of(brush) { return list.find(one => one.brush === brush) || list[0] }
}
