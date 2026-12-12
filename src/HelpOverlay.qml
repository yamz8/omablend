import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Every key and mouse gesture the app answers, the window's and the
// viewport's, grouped. The groups flow into as many columns as fit and the
// whole scrolls, so it fits the window at its smallest.
Popup {
    id: help

    property bool rightToLeft: false

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent.width - 32, 980)
    height: Math.min(parent.height - 32, implicitHeight)
    modal: true
    focus: true
    padding: 20
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    Shortcut { sequence: "?"; enabled: help.opened; onActivated: help.close() }

    readonly property var groups: [
        {
            title: qsTr("Objects"),
            keys: [
                { keys: "Space", action: qsTr("Add an object") },
                { keys: "Shift+D", action: qsTr("Duplicate the selected object") },
                { keys: "Delete", action: qsTr("Remove the selected object") },
                { keys: "Tab  ↓", action: qsTr("Select the next object") },
                { keys: "Shift+Tab  ↑", action: qsTr("Select the previous object") },
                { keys: "F2", action: qsTr("Rename the selected object") },
                { keys: "Esc", action: qsTr("Clear the selection") },
                { keys: qsTr("Click"), action: qsTr("Select an object") }
            ]
        },
        {
            title: qsTr("Move, rotate, scale"),
            keys: [
                { keys: "G", action: qsTr("Move the selected object") },
                { keys: "R", action: qsTr("Rotate the selected object") },
                { keys: "S", action: qsTr("Scale the selected object") },
                { keys: "X  Y  Z", action: qsTr("Lock to an axis") },
                { keys: "Ctrl", action: qsTr("Snap while held") },
                { keys: qsTr("Return, click"), action: qsTr("Confirm") },
                { keys: qsTr("Esc, right click"), action: qsTr("Cancel") }
            ]
        },
        {
            title: qsTr("View"),
            keys: [
                { keys: "1  3  7", action: qsTr("Front, side, and top view") },
                { keys: "Home", action: qsTr("Show the whole scene") },
                { keys: ".", action: qsTr("Frame the selected object") },
                { keys: qsTr("Middle drag"), action: qsTr("Orbit") },
                { keys: qsTr("Alt+drag"), action: qsTr("Orbit") },
                { keys: qsTr("Shift+middle drag"), action: qsTr("Pan") },
                { keys: qsTr("Wheel"), action: qsTr("Zoom") }
            ]
        },
        {
            title: qsTr("Scene"),
            keys: [
                { keys: "Ctrl+Z", action: qsTr("Undo") },
                { keys: "Ctrl+Shift+Z", action: qsTr("Redo") },
                { keys: "Ctrl+N", action: qsTr("New scene") },
                { keys: "Ctrl+O", action: qsTr("Open a scene") },
                { keys: "Ctrl+S", action: qsTr("Save") },
                { keys: "Ctrl+Shift+S", action: qsTr("Save as") },
                { keys: "Ctrl+E", action: qsTr("Export as OBJ") },
                { keys: "?", action: qsTr("Show or hide the shortcuts") },
                { keys: "Q", action: qsTr("Quit") }
            ]
        }
    ]

    contentItem: ColumnLayout {
        spacing: 12
        // A popup is not an Item and doesn't inherit the window's
        // mirroring, so its content opts in.
        LayoutMirroring.enabled: help.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            text: qsTr("Keys and mouse")
            font.pixelSize: 18
            font.bold: true
        }

        Flickable {
            id: scroller
            objectName: "helpScroller"
            Layout.fillWidth: true
            Layout.fillHeight: true
            implicitHeight: flow.implicitHeight
            contentWidth: width
            contentHeight: flow.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            Flow {
                id: flow
                width: scroller.width
                spacing: 24

                Repeater {
                    model: help.groups
                    delegate: ColumnLayout {
                        id: group
                        required property var modelData
                        // As many columns as fit: four on a wide window, two
                        // at the smallest.
                        width: Math.max(260, Math.floor((flow.width - flow.spacing * (help.columns - 1)) / help.columns))
                        spacing: 6

                        Label {
                            text: group.modelData.title
                            font.bold: true
                            color: theme.accent
                        }
                        Repeater {
                            model: group.modelData.keys
                            delegate: RowLayout {
                                id: line
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 12

                                Label {
                                    Layout.preferredWidth: 104
                                    text: line.modelData.keys
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: line.modelData.action
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    readonly property int columns: Math.max(1, Math.min(4, Math.floor((width - 2 * padding + 24) / (260 + 24))))
}
