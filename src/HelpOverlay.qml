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

    // From the moment it starts to open until it starts to close. `opened`
    // waits for the opening animation, and a key pressed meanwhile would
    // reach the window, or the viewport, instead.
    property bool active: false
    onAboutToShow: {
        active = true
        scroller.contentY = 0
    }
    onAboutToHide: active = false

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent.width - 32, 980)
    height: Math.min(parent.height - 32, implicitHeight)
    modal: true
    // Material dims with a light wash, which greys out a dark theme; this
    // one darkens with the theme's own background.
    Overlay.modal: Rectangle {
        color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.7)
    }
    focus: true
    padding: 20
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    Shortcut { sequence: "?"; enabled: help.active; onActivated: help.close() }
    // The keyboard scrolls it too, when it doesn't fit.
    Shortcut { sequence: "Down"; enabled: help.active; onActivated: help.scrollBy(40) }
    Shortcut { sequence: "Up"; enabled: help.active; onActivated: help.scrollBy(-40) }
    Shortcut { sequence: "PgDown"; enabled: help.active; onActivated: help.scrollBy(scroller.height - 40) }
    Shortcut { sequence: "PgUp"; enabled: help.active; onActivated: help.scrollBy(40 - scroller.height) }

    function scrollBy(delta) {
        scroller.contentY = Math.max(0, Math.min(scroller.contentHeight - scroller.height, scroller.contentY + delta))
    }


    // The keys' own font, which the labels take from the popup: measured
    // in the application's default one instead, the widest of a group could
    // come out narrower than it draws and wrap.
    FontMetrics {
        id: keyMetrics
        font.family: help.font.family
        font.pixelSize: help.font.pixelSize
        font.bold: true
    }

    readonly property var groups: [
        {
            title: qsTr("Objects"),
            keys: [
                { keys: "Space", action: qsTr("Add an object") },
                { keys: "Shift+D", action: qsTr("Duplicate the selection") },
                { keys: "Alt+D", action: qsTr("Make linked copies, changed together") },
                { keys: "Alt+U", action: qsTr("Make a linked copy its own") },
                { keys: "Delete", action: qsTr("Remove the selection") },
                { keys: "↓", action: qsTr("Select the next object") },
                { keys: "↑", action: qsTr("Select the previous object") },
                { keys: "Tab", action: qsTr("Edit the active object's mesh or curve") },
                { keys: "F2", action: qsTr("Rename the active object") },
                { keys: qsTr("Click"), action: qsTr("Select an object") },
                { keys: qsTr("Shift+click"), action: qsTr("Add or remove an object") },
                { keys: qsTr("Drag"), action: qsTr("Select what a box takes in") },
                { keys: qsTr("Shift+drag"), action: qsTr("Add what a box takes in") },
                { keys: "A", action: qsTr("Select all") },
                { keys: qsTr("Alt+A, Esc"), action: qsTr("Select none") },
                { keys: "H", action: qsTr("Hide the selection") },
                { keys: "Alt+H", action: qsTr("Show every object") },
                { keys: "M", action: qsTr("Put the selection in a collection") },
                { keys: "K", action: qsTr("Have the scene keep something as it is") },
                { keys: "N", action: qsTr("The nodes of its recipe") },
                { keys: "V", action: qsTr("Compare the scene's variants and take from them") },
                { keys: "B", action: qsTr("See the scene as it was before an agent's change, or after") },
                { keys: "Shift+B", action: qsTr("Dismiss an agent's change") },
                { keys: "Ctrl+P", action: qsTr("Parent the selection to the active object") },
                { keys: "Alt+P", action: qsTr("Clear the selection's parents") },
                { keys: "Ctrl+-", action: qsTr("Cut the others out of the active object") },
                { keys: "Ctrl++", action: qsTr("Join the others into the active object") },
                { keys: "Ctrl+*", action: qsTr("Keep what they have in common") },
                { keys: "Ctrl+Alt+-", action: qsTr("The same for good, the others gone") }
            ]
        },
        {
            title: qsTr("Move, rotate, scale"),
            keys: [
                { keys: "G", action: qsTr("Move the selection") },
                { keys: "R", action: qsTr("Rotate the selection") },
                { keys: "S", action: qsTr("Scale the selection") },
                { keys: "X  Y  Z", action: qsTr("Lock to an axis") },
                { keys: "0–9  .  -", action: qsTr("Type an exact amount") },
                { keys: "Ctrl", action: qsTr("Snap while held") },
                { keys: qsTr("Return, click"), action: qsTr("Confirm") },
                { keys: qsTr("Esc, right click"), action: qsTr("Cancel") },
                { keys: "Ctrl+Z", action: qsTr("Cancel") }
            ]
        },
        {
            title: qsTr("View"),
            keys: [
                { keys: "1  3  7", action: qsTr("Front, side, and top view") },
                { keys: "Alt+1  3  7", action: qsTr("The same, in edit mode too") },
                { keys: "Home", action: qsTr("Show the whole scene") },
                { keys: ".", action: qsTr("Frame the selection") },
                { keys: "Z", action: qsTr("Next view: solid, wireframe, material, traced") },
                { keys: "Shift+Z", action: qsTr("Previous view") },
                { keys: qsTr("Middle drag"), action: qsTr("Orbit") },
                { keys: qsTr("Alt+drag"), action: qsTr("Orbit") },
                { keys: qsTr("Shift+middle drag"), action: qsTr("Pan") },
                { keys: qsTr("Wheel"), action: qsTr("Zoom") }
            ]
        },
        {
            title: qsTr("Lights and camera"),
            keys: [
                { keys: qsTr("Space, A"), action: qsTr("Add an area light, a softbox") },
                { keys: qsTr("Space, 7 8 9 0"), action: qsTr("Add a sun, point light, spot light, or camera") },
                { keys: "0", action: qsTr("Look through the camera, or back") },
                { keys: "Ctrl+Alt+0", action: qsTr("Put the camera at this view") },
                { keys: "Ctrl+0", action: qsTr("Make the selected camera the one that renders") },
                { keys: "F12", action: qsTr("Render the camera's view to a PNG") },
                { keys: "Ctrl+F12", action: qsTr("Render the animation to a video or a PNG per frame") }
            ]
        },
        {
            title: qsTr("Animation"),
            keys: [
                { keys: "I", action: qsTr("Key the selection's position, rotation and scale") },
                { keys: "Alt+I", action: qsTr("Remove the selection's keys at this frame") },
                { keys: "Shift+I", action: qsTr("Retime: move, slow or speed up keys") },
                { keys: "Shift+G", action: qsTr("Let the selection fall, or be cloth") },
                { keys: "P", action: qsTr("Play or pause") },
                { keys: "←  →", action: qsTr("The frame before or after") },
                { keys: "Shift+←  →", action: qsTr("The key before or after") },
                { keys: "Ctrl+←  →", action: qsTr("The first or last frame") },
                { keys: qsTr("Click a ◆"), action: qsTr("Key that value, or remove its key here") },
                { keys: qsTr("Drag a key"), action: qsTr("Move the selected keys; Ctrl copies them") }
            ]
        },
        {
            title: qsTr("Properties"),
            keys: [
                { keys: "F2, Tab", action: qsTr("Into the fields, and on to the next") },
                { keys: "↑  ↓", action: qsTr("Nudge the number being typed") },
                { keys: "←  →, 1  2  3", action: qsTr("Pick the shading, once Tab is on it") },
                { keys: "Space, Return", action: qsTr("Press a modifier's button, once Tab is on it") },
                { keys: "Esc", action: qsTr("Put back what was typed, or a slider's drag") }
            ]
        },
        {
            title: qsTr("Edit mode"),
            keys: [
                { keys: "Tab", action: qsTr("Back to object mode") },
                { keys: "1  2  3", action: qsTr("Pick vertices, edges, or faces") },
                { keys: qsTr("Click"), action: qsTr("Select a vertex, edge, or face") },
                { keys: qsTr("Shift+click"), action: qsTr("Add or remove one") },
                { keys: "A", action: qsTr("Select all") },
                { keys: qsTr("Alt+A, Esc"), action: qsTr("Select none") },
                { keys: "G  R  S", action: qsTr("Move, rotate, or scale the selection") },
                { keys: "E", action: qsTr("Extrude, then move along the normal") },
                { keys: "I", action: qsTr("Inset the selected faces") },
                { keys: "Ctrl+B", action: qsTr("Bevel the selected edges") },
                { keys: "Ctrl+R", action: qsTr("Cut a loop across the edge under the pointer") },
                { keys: "W", action: qsTr("Subdivide the selected faces") },
                { keys: "M", action: qsTr("Mark the selected edges as seams, or unmark them") },
                { keys: "Shift+M", action: qsTr("Mark the selected edges as sharp, or unmark them") },
                { keys: "U", action: qsTr("Unwrap the mesh for its texture") },
                { keys: qsTr("X, Delete"), action: qsTr("Delete the selection") }
            ]
        },
        {
            title: qsTr("Sculpt mode"),
            keys: [
                { keys: "Ctrl+Tab", action: qsTr("Sculpt the active object with brushes") },
                { keys: qsTr("Drag"), action: qsTr("Draw with the brush") },
                { keys: qsTr("Ctrl+drag"), action: qsTr("The brush turned round: carve in") },
                { keys: qsTr("Shift+drag"), action: qsTr("Smooth it out") },
                { keys: "F", action: qsTr("Change the brush's size") },
                { keys: "Shift+F", action: qsTr("Change the brush's strength") },
                { keys: "X  I  G  S  P  R  M", action: qsTr("Draw, inflate, grab, smooth, pinch, rough, mask") },
                { keys: "Shift+C, Shift+T", action: qsTr("Crease, flatten") },
                { keys: "Esc", action: qsTr("Take back the stroke being drawn") }
            ]
        },
        {
            title: qsTr("Editing a curve"),
            keys: [
                { keys: qsTr("Drag"), action: qsTr("Move a point or a handle") },
                { keys: qsTr("Ctrl+click"), action: qsTr("Add a point on the curve, or after its end") },
                { keys: "E", action: qsTr("Extend the selected end") },
                { keys: "W", action: qsTr("Add points between the selected ones") },
                { keys: "V", action: qsTr("Make a corner, or smooth again") },
                { keys: "C", action: qsTr("Join the ends, or part them") },
                { keys: "Alt+S", action: qsTr("Change the thickness at the selected points") },
                { keys: "Ctrl+T", action: qsTr("Twist the curve at the selected points") }
            ]
        },
        {
            title: qsTr("A recipe's nodes"),
            keys: [
                { keys: "←  →  ↑  ↓", action: qsTr("Choose a node") },
                { keys: "Return", action: qsTr("Its fields, where the board is narrow") },
                { keys: "Ctrl+↑, Ctrl+↓", action: qsTr("A higher or lower board") },
                { keys: "A", action: qsTr("Add a node") },
                { keys: "Delete", action: qsTr("Remove the node") },
                { keys: "Home", action: qsTr("Show them all") },
                { keys: qsTr("Ctrl+wheel"), action: qsTr("Zoom") },
                { keys: qsTr("N, Esc"), action: qsTr("Close them") }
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
                { keys: "Ctrl+E", action: qsTr("Export as OBJ, glTF, STL, USD, USDC, or USDZ") },
                { keys: "Ctrl+I", action: qsTr("Import a glTF, FBX, USD or OBJ") },
                { keys: "/", action: qsTr("Ask your agent to change the scene") },
                { keys: "?", action: qsTr("Show or hide the shortcuts") },
                { keys: "Q", action: qsTr("Quit") }
            ]
        },
        {
            title: qsTr("Toolbar and menu"),
            keys: [
                { keys: "T", action: qsTr("Hide or show the toolbar") },
                { keys: "F10", action: qsTr("To the toolbar, or the menu when it is hidden") },
                { keys: "←  →", action: qsTr("Along the toolbar") }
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
            horizontalAlignment: Text.AlignLeft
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
            // Always shown when there is more, so it's clear there is.
            readonly property bool scrolls: contentHeight > height + 1
            ScrollBar.vertical: ScrollBar {
                id: bar
                objectName: "helpScrollBar"
                policy: scroller.scrolls ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            }

            Flow {
                id: flow
                // Always clear of the scroll bar: making room only once it
                // shows would narrow the columns, wrap more lines, and keep
                // it showing for good.
                x: bar.mirrored ? bar.width + 8 : 0
                width: scroller.width - bar.width - 8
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
                        // The keys take the width of the widest in the group,
                        // up to half of it; a longer one wraps.
                        readonly property real keyWidth: Math.min(width * 0.5,
                            Math.ceil(Math.max(...modelData.keys.map(line => keyMetrics.advanceWidth(line.keys)))) + 2)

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
                                    Layout.preferredWidth: group.keyWidth
                                    Layout.alignment: Qt.AlignTop
                                    text: line.modelData.keys
                                    font.bold: true
                                    wrapMode: Text.Wrap
                                }
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignLeft
                                    Layout.alignment: Qt.AlignTop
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
