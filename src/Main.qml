import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 960
    height: 680
    minimumWidth: 640
    minimumHeight: 460
    visible: true
    title: qsTr("%1 — Omablend").arg((backend.fileName || qsTr("Untitled")) + (unsaved ? " ●" : ""))
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft

    // Whether there is work to lose. Every question before discarding work
    // reads this one property.
    property bool unsaved: backend.dirty

    // The keyboard belongs to a text field or a popup: the window's
    // single-key shortcuts, and the viewport's, are off, or typing a G in a
    // name would start a move.
    // A control that takes single keys itself (the shading choice) says so
    // with a holdsKeys property, which no other item has.
    function holdsKeys(item) { return item !== null && item["holdsKeys"] === true }
    readonly property bool typing: activeFocusItem instanceof TextInput || holdsKeys(activeFocusItem)
        || properties.materialDragging || addMenu.active || help.active || unsavedDialog.active || exportMenu.active
    // The window's own shortcuts also wait while the viewport drags out a
    // transform: it owns Escape and Return then, and removing or swapping
    // the object under the pointer mid-drag would pull it out from under it.
    // And while a save through the file dialog is out, so nothing replaces
    // what waits on it, or an open, which would replace what was made
    // meanwhile; the same for an export's dialog and a render's.
    readonly property bool idle: !typing && viewport.mode === "" && !awaitingDialog
    // False only once the viewport says it can't draw; a viewport that
    // doesn't say counts as drawing.
    readonly property bool canRender: drawsIn(viewport)
    function drawsIn(view) { return view.canRender !== false }

    // In edit mode the viewport owns Delete, Backspace and Escape, which act
    // on the mesh's elements, and adding or duplicating objects waits. Tab
    // is the viewport's too, entering and leaving edit mode.
    Shortcut { sequence: "Space"; enabled: win.idle && !backend.editing; onActivated: win.openAddMenu() }
    Shortcut {
        sequences: ["Delete", "Backspace"]
        enabled: win.idle && backend.selectedId >= 0 && !backend.editing
        onActivated: backend.removeSelected()
    }
    Shortcut { sequence: "Shift+D"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.duplicateSelected() }
    Shortcut { sequence: "H"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.hideSelected() }
    Shortcut { sequence: "Alt+H"; enabled: win.idle && !backend.editing; onActivated: backend.showAll() }
    // Ctrl+P parents the other selected objects to the active one, Alt+P
    // unlinks the selected objects; each says what it did in the status line.
    Shortcut { sequence: "Ctrl+P"; enabled: win.idle && !backend.editing; onActivated: backend.parentSelectedToActive() }
    Shortcut { sequence: "Alt+P"; enabled: win.idle && !backend.editing; onActivated: backend.clearSelectedParents() }
    Shortcut { sequence: "Down"; enabled: win.idle; onActivated: backend.selectNext() }
    Shortcut { sequence: "Up"; enabled: win.idle; onActivated: backend.selectPrevious() }
    Shortcut { sequence: "F2"; enabled: win.idle && backend.selectedId >= 0; onActivated: properties.rename() }
    Shortcut { sequence: "Escape"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.select(-1) }
    Shortcut { sequences: [StandardKey.Undo]; enabled: win.idle; onActivated: backend.undo() }
    Shortcut { sequences: [StandardKey.Redo]; enabled: win.idle; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl+N"; enabled: win.idle; onActivated: win.whenSaved(() => backend.newScene()) }
    Shortcut { sequence: "Ctrl+O"; enabled: win.idle; onActivated: win.whenSaved(() => { win.awaitingOpen = true; backend.chooseOpen() }) }
    Shortcut { sequence: "Ctrl+S"; enabled: win.idle; onActivated: win.save(null) }
    Shortcut { sequence: "Ctrl+Shift+S"; enabled: win.idle; onActivated: { win.pending = null; win.awaitingSave = true; backend.chooseSaveAs() } }
    Shortcut { sequence: "Ctrl+E"; enabled: win.idle; onActivated: exportMenu.openMenu() }
    // An import waits on its dialog and then on reading the file, as an open
    // does, and adds to the scene, so there is nothing to ask first.
    Shortcut { sequence: "Ctrl+I"; enabled: win.idle; onActivated: { win.awaitingOpen = true; backend.chooseImportObj() } }
    Shortcut { sequence: "?"; enabled: win.idle; onActivated: help.open() }
    Shortcut { sequence: "Q"; enabled: win.idle; onActivated: win.close() }
    // F12 renders the active camera's view and asks where to save it.
    Shortcut { sequence: "F12"; enabled: win.idle; onActivated: win.awaitingRender = renderJob.start(win.canRender) }

    // Three rows of the object list stay visible however short the window.
    readonly property int listMinimum: 104

    readonly property bool pointerOverView: pointer.hovered

    // Where the pointer was when the add menu opened: once it is open the
    // menu has the pointer, and the viewport no longer knows where it is.
    property vector3d addPoint
    // At the pointer when it is over the viewport, else in the middle.
    function openAddMenu() {
        addPoint = viewport.dropPoint()
        addMenu.openAt(pointerOverView ? viewport.mapToItem(null, pointer.point.position) : null)
    }

    // Unsaved work: `pending` is what to do once the user has answered, and
    // `awaitingSave` that a save through the file dialog is still out. A
    // save that fails or is dismissed drops what was waiting on it.
    // `awaitingOpen` is the same for an open, which waits on nothing, and
    // for an import, until its objects have landed.
    property var pending: null
    property bool awaitingSave: false
    property bool awaitingOpen: false
    // An export's dialog is out: an edit made meanwhile would land in the
    // file, which was asked for as the scene stood.
    property bool awaitingExport: false
    property bool closeConfirmed: false
    // A render from F12 until it is saved or dropped: the scene it shows
    // stays as it is meanwhile, as for a save.
    property bool awaitingRender: false

    // While a file dialog is out the window's content takes no clicks and
    // no keyboard, as its keys already wait: an edit made meanwhile would be
    // missing from the save, or replaced by the open. The keyboard goes back
    // to the viewport once the dialog answers.
    readonly property bool awaitingDialog: awaitingSave || awaitingOpen || awaitingExport || awaitingRender
    onAwaitingDialogChanged: if (!awaitingDialog && !typing) viewport.forceActiveFocus()

    // Runs the action now when nothing would be lost, else asks first.
    function whenSaved(action) {
        if (!unsaved) {
            action()
            return
        }
        pending = action
        unsavedDialog.open()
    }

    // Saves to the scene's file, or asks for one when it has none yet, then
    // runs `then` (which may be null) only if the save went through.
    function save(then) {
        // A save dialog already out answers for this one too: a second would
        // replace it, and the first one's end would be taken for this one's.
        if (awaitingSave) {
            pending = then
            return
        }
        pending = null
        if (backend.filePath === "") {
            pending = then
            awaitingSave = true
            backend.chooseSaveAs()
        } else if (backend.save() && then) {
            then()
        }
    }

    Connections {
        target: backend
        function onFinished(action, ok) {
            if (action === "open" || action === "import")
                win.awaitingOpen = false
            if (action === "export")
                win.awaitingExport = false
            if (action === "render") {
                win.awaitingRender = false
                renderJob.done()
            }
            if (action !== "save" || !win.awaitingSave)
                return
            const next = win.pending
            win.awaitingSave = false
            win.pending = null
            if (ok && next)
                next()
        }
    }

    // A field the keyboard moves into (Tab, F2) scrolls into view when the
    // window is too short to show them all.
    onActiveFocusItemChanged: {
        const field = activeFocusItem
        if (!(field instanceof TextInput) && !holdsKeys(field))
            return
        for (let up = field; up; up = up.parent) {
            if (up === properties) {
                const top = field.mapToItem(properties, 0, 0).y
                const view = propertiesScroller
                if (top < view.contentY)
                    view.contentY = Math.max(0, top - 8)
                else if (top + field.height > view.contentY + view.height)
                    view.contentY = Math.min(view.contentHeight - view.height, top + field.height - view.height + 8)
                return
            }
        }
    }

    // The close button and Q both end here.
    onClosing: close => {
        if (closeConfirmed || !unsaved)
            return
        close.accepted = false
        whenSaved(() => {
            win.closeConfirmed = true
            win.close()
        })
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        objectName: "content"
        anchors.fill: parent
        enabled: !win.awaitingDialog
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    // Under the viewport, out of sight.
                    RenderJob {
                        id: renderJob
                        objectName: "renderJob"
                        anchors.fill: parent
                    }

                    Viewport {
                        id: viewport
                        objectName: "viewport"
                        anchors.fill: parent
                        focus: true
                        // Nor while any dialog is out (a save, an open or
                        // import, an export, a render): a save or an export
                        // would write an object halfway through a grab, an
                        // open drop it, and a render show it.
                        keysEnabled: !win.typing && !win.awaitingDialog
                        // The 3D view is the same in every language: only
                        // the panels around it mirror.
                        LayoutMirroring.enabled: false
                        LayoutMirroring.childrenInherit: true

                        // Where the pointer is, for the add menu.
                        HoverHandler { id: pointer }
                    }

                    // A press in the view takes the keyboard back from a
                    // field, so G, R and S answer. It sits above the viewport
                    // and only watches: the viewport still gets the press.
                    Item {
                        anchors.fill: viewport
                        PointHandler {
                            acceptedButtons: Qt.AllButtons
                            onActiveChanged: if (active && !viewport.activeFocus) viewport.forceActiveFocus()
                        }
                    }

                    // Say plainly when there is nothing to see and why.
                    Rectangle {
                        objectName: "noRenderer"
                        anchors.fill: parent
                        visible: !win.canRender
                        color: theme.background

                        ColumnLayout {
                            anchors.centerIn: parent
                            width: Math.min(parent.width - 48, 420)
                            spacing: 8
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                text: qsTr("3D needs a GPU renderer")
                                font.pixelSize: 18
                                font.bold: true
                            }
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                text: qsTr("This display draws with Qt's software renderer, which can't show the scene. You can still add, edit, save and export objects.")
                                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: theme.colors.selection
                }

                // The side panel: the objects, then the selected one's
                // properties, which take the height they need and scroll
                // when the window is too short for them.
                Rectangle {
                    Layout.preferredWidth: 280
                    Layout.fillHeight: true
                    color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.03)

                    ColumnLayout {
                        id: sideColumn
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 8

                        // What the list keeps when the properties want the
                        // room: all its rows, up to nearly half the panel.
                        // With less, picking another object meant scrolling
                        // a list four rows tall.
                        readonly property int listShare: Math.max(win.listMinimum,
                                                                  Math.min(objectList.contentHeight, Math.round(height * 0.45)))

                        Label {
                            text: qsTr("Objects")
                            font.bold: true
                        }
                        ObjectList {
                            id: objectList
                            objectName: "objectList"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: sideColumn.listShare
                            keyHome: viewport
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            color: theme.colors.selection
                        }

                        Label {
                            text: qsTr("Properties")
                            font.bold: true
                        }
                        Flickable {
                            id: propertiesScroller
                            Layout.fillWidth: true
                            // All it needs when there is room; else what the
                            // list leaves it, scrolling the rest.
                            Layout.preferredHeight: Math.min(properties.implicitHeight, sideColumn.height - sideColumn.listShare - 80)
                            contentWidth: width
                            contentHeight: properties.implicitHeight
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            readonly property bool scrolls: contentHeight > height + 1
                            ScrollBar.vertical: ScrollBar {
                                id: propertiesBar
                                policy: propertiesScroller.scrolls ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                            }

                            // Room beside the fields for the scroll bar when
                            // it shows.
                            Item {
                                width: propertiesScroller.width
                                height: properties.implicitHeight
                                PropertyPanel {
                                    id: properties
                                    objectName: "properties"
                                    anchors.fill: parent
                                    // Mirroring moves this margin to the left
                                    // with the scroll bar.
                                    anchors.rightMargin: propertiesScroller.scrolls ? propertiesBar.width + 4 : 0
                                    keyHome: viewport
                                }
                            }
                        }
                    }
                }
            }

            StatusLine {
                Layout.fillWidth: true
                mode: viewport.mode
                axis: viewport.axis
                viewMode: viewport.viewMode
            }
        }
    }

    AddMenu {
        id: addMenu
        objectName: "addMenu"
        rightToLeft: win.rightToLeft
        onChosen: kind => backend.add(kind, win.addPoint)
        onClosed: viewport.forceActiveFocus()
    }

    ExportMenu {
        id: exportMenu
        objectName: "exportMenu"
        rightToLeft: win.rightToLeft
        onChosen: format => {
            // Set before asking: without a dialog it answers at once.
            win.awaitingExport = true
            if (format === "glb")
                backend.chooseExportGltf()
            else if (format === "stl")
                backend.chooseExportStl()
            else
                backend.chooseExportObj()
        }
        onClosed: viewport.forceActiveFocus()
    }

    HelpOverlay {
        id: help
        objectName: "help"
        rightToLeft: win.rightToLeft
        onClosed: viewport.forceActiveFocus()
    }

    UnsavedDialog {
        id: unsavedDialog
        objectName: "unsavedDialog"
        rightToLeft: win.rightToLeft
        fileName: backend.fileName || qsTr("Untitled")
        onSaveChosen: win.save(win.pending)
        onDiscardChosen: {
            const next = win.pending
            win.pending = null
            if (next)
                next()
        }
        onCancelled: win.pending = null
        onClosed: viewport.forceActiveFocus()
    }
}
