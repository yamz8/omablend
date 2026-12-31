import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Omablend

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
    readonly property bool typing: activeFocusItem instanceof TextInput || holdsKeys(activeFocusItem) || occupied
    // Something is open over the window, or held in the panel.
    readonly property bool occupied: properties.materialDragging || addMenu.active || collectionMenu.active || help.active || variantsView.active || unsavedDialog.active || diskDialog.active || askDialog.active || retimeDialog.active || fallDialog.active
        || recoveryDialog.active || exportMenu.active || mainMenu.active || brushMenu.active
        || renderAnimation.active
    // The window's own shortcuts also wait while the viewport drags out a
    // transform: it owns Escape and Return then, and removing or swapping
    // the object under the pointer mid-drag would pull it out from under it.
    // And while a save through the file dialog is out, so nothing replaces
    // what waits on it, or an open, which would replace what was made
    // meanwhile; the same for an export's dialog and a render's.
    readonly property bool idle: !typing && free
    readonly property bool free: viewport.mode === "" && !viewport.brushing && !awaitingDialog && !renderAnimation.busy
    // Undo, saving and the like are on Ctrl, which no button, choice or board that
    // holds the keyboard has a use for, so they go on working there: a node deleted
    // on the board comes back with Ctrl+Z. A field undoes its own typing, and saving
    // takes in what is typed, as leaving the field would.
    readonly property bool writing: activeFocusItem instanceof TextInput || activeFocusItem instanceof TextEdit
    readonly property bool commands: free && !occupied && !writing
    readonly property bool saves: free && !occupied
    function finishTyping() { if (writing) viewport.forceActiveFocus() }

    WindowMemory { id: memory; objectName: "windowMemory" }
    // False only once the viewport says it can't draw; a viewport that
    // doesn't say counts as drawing.
    readonly property bool canRender: drawsIn(viewport)
    // What keeps the scene as it is, if anything: an edit from the command
    // line waits for it, and is told which it is (see livesession.h).
    readonly property string sceneHolder: renderAnimation.busy ? "render"
        : awaitingDialog || renderAnimation.active || unsavedDialog.active || diskDialog.active || recoveryDialog.active ? "dialog" : ""
    // Material's tooltips are grey whatever the theme, and in a light one their
    // words were as dark. All of them are one, so it is dressed here.
    Component {
        id: tipGround
        Rectangle {
            color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.08))
            border.color: theme.colors.selection
            radius: Math.min(4, theme.radius)
        }
    }
    Component.onCompleted: {
        const tip = viewport.ToolTip.toolTip
        tip.background = tipGround.createObject(win.contentItem)
        tip.font.pixelSize = 12
        tip.padding = 6
        tip.leftPadding = 10
        tip.rightPadding = 10
    }
    function drawsIn(view) { return view.canRender !== false }

    // In edit mode the viewport owns Delete, Backspace and Escape, which act
    // on the mesh's elements, and adding or duplicating objects waits. Tab
    // is the viewport's too, entering and leaving edit mode.
    Shortcut { id: addKey; sequence: "Space"; enabled: win.idle && !backend.editing; onActivated: win.openAddMenu() }
    Shortcut {
        sequences: ["Delete", "Backspace"]
        enabled: win.idle && backend.selectedId >= 0 && !backend.editing
        onActivated: backend.removeSelected()
    }
    Shortcut { sequence: "Shift+D"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.duplicateSelected() }
    // Copies that go on sharing the shape and material; Alt+U parts them.
    Shortcut { sequence: "Alt+D"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.duplicateSelected(true) }
    Shortcut { sequence: "Alt+U"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.unlinkSelected() }
    Shortcut { sequence: "H"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: backend.hideSelected() }
    Shortcut { sequence: "Alt+H"; enabled: win.idle && !backend.editing; onActivated: backend.showAll() }
    // Which collection the selection goes in; in edit mode M marks seams.
    Shortcut { sequence: "M"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: win.openCollectionMenu(null) }
    // The scene and its variants, side by side.
    Shortcut {
        sequence: "V"
        enabled: win.idle && !backend.editing
        onActivated: if (!variantsView.show()) win.say(qsTr("This scene has no variants. Ask an agent to try something on a few."))
    }
    // What an agent changed: the scene as it was, and after it again.
    Shortcut { sequence: "B"; enabled: win.idle && !backend.editing && backend.change.items !== undefined; onActivated: backend.toggleChange() }
    Shortcut { sequence: "Shift+B"; enabled: win.idle && backend.change.items !== undefined; onActivated: backend.dismissChange() }
    // What the selected object's recipe is made by.
    Shortcut { sequence: "N"; enabled: win.idle && recipeBoard.index >= 0 && !backend.editing; onActivated: recipeBoard.show(recipeBoard.index) }
    // What one object keeps, or one to another; see rules.h.
    Shortcut { sequence: "K"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing; onActivated: collectionMenu.openToKeep(win.menuPoint()) }
    // The solids: the other selected objects cut out of the active one,
    // joined into it, or only what they share kept.
    readonly property bool combines: idle && !backend.editing && backend.selectedCount > 1
    Shortcut { sequence: "Ctrl+-"; enabled: win.combines; onActivated: backend.cutSelected("difference") }
    Shortcut { sequences: ["Ctrl++", "Ctrl+="]; enabled: win.combines; onActivated: backend.cutSelected("union") }
    Shortcut { sequences: ["Ctrl+*", "Ctrl+8"]; enabled: win.combines; onActivated: backend.cutSelected("intersection") }
    // The same for good, the others gone.
    Shortcut { sequence: "Ctrl+Alt+-"; enabled: win.combines; onActivated: backend.combineSelected("difference") }
    Shortcut { sequences: ["Ctrl+Alt++", "Ctrl+Alt+="]; enabled: win.combines; onActivated: backend.combineSelected("union") }
    Shortcut { sequences: ["Ctrl+Alt+*", "Ctrl+Alt+8"]; enabled: win.combines; onActivated: backend.combineSelected("intersection") }
    // Ctrl+P parents the other selected objects to the active one, Alt+P
    // unlinks the selected objects; each says what it did in the status line.
    Shortcut { sequence: "Ctrl+P"; enabled: win.idle && !backend.editing; onActivated: backend.parentSelectedToActive() }
    Shortcut { sequence: "Alt+P"; enabled: win.idle && !backend.editing; onActivated: backend.clearSelectedParents() }
    Shortcut { sequence: "Down"; enabled: win.idle; onActivated: objectList.step(1) }
    Shortcut { sequence: "Up"; enabled: win.idle; onActivated: objectList.step(-1) }
    Shortcut { sequence: "F2"; enabled: win.idle && backend.selectedId >= 0; onActivated: properties.rename() }
    Shortcut { sequence: "Escape"; enabled: win.idle && backend.selectedId >= 0 && !backend.editing && !curveEditor.active; onActivated: backend.select(-1) }
    Shortcut { id: undoKey; sequences: [StandardKey.Undo]; enabled: win.commands; onActivated: backend.undo() }
    Shortcut { id: redoKey; sequences: [StandardKey.Redo]; enabled: win.commands; onActivated: backend.redo() }
    // The agent works on the scene's file, through the window, so a scene
    // that has none is saved first.
    Shortcut {
        sequence: "/"
        enabled: win.idle
        onActivated: backend.filePath === "" ? win.save(() => askDialog.open()) : askDialog.open()
    }
    Shortcut { id: newKey; sequence: "Ctrl+N"; enabled: win.commands; onActivated: win.whenSaved(() => backend.newScene()) }
    Shortcut { id: openKey; sequence: "Ctrl+O"; enabled: win.commands; onActivated: win.whenSaved(() => { win.awaitingOpen = true; backend.chooseOpen() }) }
    Shortcut { id: saveKey; sequence: "Ctrl+S"; enabled: win.saves; onActivated: { win.finishTyping(); win.save(null) } }
    Shortcut { id: saveAsKey; sequence: "Ctrl+Shift+S"; enabled: win.saves; onActivated: { win.finishTyping(); win.pending = null; win.awaitingSave = true; backend.chooseSaveAs() } }
    Shortcut { id: exportKey; sequence: "Ctrl+E"; enabled: win.idle; onActivated: exportMenu.openMenu() }
    // An import waits on its dialog and then on reading the file, as an open
    // does, and adds to the scene, so there is nothing to ask first.
    Shortcut { id: importKey; sequence: "Ctrl+I"; enabled: win.idle; onActivated: { win.awaitingOpen = true; backend.chooseImportObj() } }
    Shortcut { id: helpKey; sequence: "?"; enabled: win.idle; onActivated: help.open() }
    Shortcut { sequence: "Q"; enabled: win.idle; onActivated: win.close() }
    // F12 renders the active camera's view and asks where to save it.
    Shortcut { id: renderKey; sequence: "F12"; enabled: win.idle; onActivated: win.awaitingRender = renderJob.start(win.canRender) }
    // Ctrl+F12 renders the whole frame range, to a video or a PNG per frame.
    Shortcut { id: animationKey; sequence: "Ctrl+F12"; enabled: win.idle; onActivated: renderAnimation.open() }
    // The toolbar is there for whoever hasn't the keys by heart; T puts it away.
    Shortcut { id: toolbarKey; sequence: "T"; enabled: win.idle; onActivated: memory.toolbar = !memory.toolbar }
    // The keyboard to the toolbar, or, with that away, straight to the menu.
    Shortcut { sequence: "F10"; enabled: win.commands; onActivated: memory.toolbar ? toolbar.takeKeyboard() : win.openMainMenu() }

    // The animation keys. Edit mode holds the frame still, as the timeline
    // does, so they wait there; none of them is one of edit mode's own.
    readonly property bool animationKeys: idle && !backend.editing
    Shortcut { sequence: "I"; enabled: win.animationKeys; onActivated: win.insertKey() }
    Shortcut { sequence: "Alt+I"; enabled: win.animationKeys; onActivated: win.removeKey() }
    Shortcut { id: fallKey; sequence: "Shift+G"; enabled: win.idle && backend.selectedId >= 0 && !backend.sculpting; onActivated: win.letFall(backend.editing) }
    Shortcut { sequence: "Shift+I"; enabled: win.idle && !backend.editing; onActivated: retimeDialog.openAt(backend.currentFrame, win.keySelection) }
    Shortcut { sequence: "P"; enabled: win.animationKeys; onActivated: backend.togglePlaying() }
    Shortcut { sequence: "Left"; enabled: win.animationKeys; onActivated: backend.currentFrame = backend.currentFrame - 1 }
    Shortcut { sequence: "Right"; enabled: win.animationKeys; onActivated: backend.currentFrame = backend.currentFrame + 1 }
    Shortcut {
        sequence: "Shift+Left"
        enabled: win.animationKeys
        onActivated: if (!backend.previousKey()) win.say(qsTr("No key before frame %1").arg(win.frameText()))
    }
    Shortcut {
        sequence: "Shift+Right"
        enabled: win.animationKeys
        onActivated: if (!backend.nextKey()) win.say(qsTr("No key after frame %1").arg(win.frameText()))
    }
    Shortcut { sequence: "Ctrl+Left"; enabled: win.animationKeys; onActivated: backend.currentFrame = backend.firstFrame }
    Shortcut { sequence: "Ctrl+Right"; enabled: win.animationKeys; onActivated: backend.currentFrame = backend.lastFrame }

    // The keys selected on the timeline, by frame: the window's, not the
    // scene's, so never saved or undone. They are the selected objects'
    // keys, so another selection drops them, and so does a key going away.
    property var keySelection: []
    Connections {
        target: backend
        function onSelectionChanged() { win.keySelection = [] }
        // What the backend has to say is newer than a key's message.
        function onNoticeChanged() { win.keyMessage = "" }
        function onKeysChanged() {
            const keys = Array.from(backend.keyFrames)
            const kept = win.keySelection.filter(frame => keys.includes(frame))
            if (kept.length !== win.keySelection.length)
                win.keySelection = kept
        }
    }
    // Naming the keys makes a binding follow a change of ease, which comes
    // with keysChanged.
    function easeOf(frames, keys) {
        void keys
        return frames.length > 0 ? backend.keyEase(frames) : ""
    }
    // A moved selection goes with its keys; a copy leaves it on the
    // originals. Taken before the move, which prunes what it moved away.
    function moveKeys(delta, copy) {
        const frames = keySelection.slice()
        if (copy) {
            backend.copyKeys(frames, delta)
        } else if (backend.moveKeys(frames, delta)) {
            keySelection = frames.map(frame => frame + delta)
        }
    }

    // What a key action did, for a moment in the status line: the backend
    // says nothing for them.
    property string keyMessage: ""
    // The frame as the timeline writes it.
    function frameText() { return timeline.label(backend.currentFrame, translator.language) }
    function say(text) {
        keyMessage = text
        messageTimer.restart()
    }
    Timer {
        id: messageTimer
        interval: 3000
        onTriggered: win.keyMessage = ""
    }
    function insertKey() {
        if (backend.selectedId < 0) {
            say(qsTr("Select an object to set a key"))
            return
        }
        // Pressed again on the same pose it changes nothing, but the key is
        // there all the same.
        backend.insertKey()
        if (backend.keyedAtFrame)
            say(qsTr("Key set at frame %1").arg(frameText()))
    }
    function removeKey() {
        say(backend.removeKey() ? qsTr("Keys removed at frame %1").arg(frameText())
                                : qsTr("No key at frame %1 to remove").arg(frameText()))
    }

    function openMainMenu() { mainMenu.openUnder(memory.toolbar ? toolbar.menuItem : null) }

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

    // Where the selection goes: at a point in the window, else where the
    // pointer is over the viewport, else in the middle.
    function openCollectionMenu(point) {
        collectionMenu.openToMove(point ? point : menuPoint())
    }
    function menuPoint() { return pointerOverView ? viewport.mapToItem(null, pointer.point.position) : null }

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
        } else if (backend.save()) {
            if (then)
                then()
        } else if (backend.diskConflict) {
            // The save waits on the answer: keeping this scene saves it.
            savingOver = true
            pending = then
            diskDialog.open()
        }
    }

    // Another program changed the file under unsaved work: asked once, when
    // the window is free, and again by a save.
    property bool savingOver: false
    readonly property bool askAboutDisk: backend.diskConflict && idle
    // Not from inside the change: the open dialog is what ends idle.
    onAskAboutDiskChanged: if (askAboutDisk) Qt.callLater(askDisk)
    function askDisk() {
        if (!askAboutDisk || diskAsked)
            return
        diskAsked = true
        diskDialog.open()
    }
    property bool diskAsked: false
    Connections {
        target: backend
        function onDiskConflictChanged() { if (!backend.diskConflict) win.diskAsked = false }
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

                ColumnLayout {
                    id: viewColumn
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    ViewToolbar {
                        id: toolbar
                        objectName: "toolbar"
                        Layout.fillWidth: true
                        visible: memory.toolbar
                        keyHome: viewport
                        view: viewport
                        keys: ({add: addKey})
                        brushes: brushNames
                        onMenuAsked: win.openMainMenu()
                        onBrushesAsked: brushMenu.openUnder(toolbar.brushItem)
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        // The animation's frames are drawn here too, and its dialog
                        // is asked for with Ctrl+F12.
                        RenderAnimation {
                            id: renderAnimation
                            objectName: "renderAnimation"
                            anchors.fill: parent
                            scene: backend
                            render: animationRender
                            canRender: win.canRender
                            blocked: renderJob.busy
                            rightToLeft: win.rightToLeft
                        }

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
                            onWordsWanted: properties.editText()
                            onRefused: mode => win.say(mode === "brush" ? qsTr("The faces here are too large for this brush: remesh to smaller ones, or make the brush larger")
                                : mode === "flat" ? qsTr("Its scale is 0 along an axis, which leaves nothing to sculpt: give it a scale first")
                                : mode === "inset" ? qsTr("Select faces with an edge around them to inset")
                                : mode === "bevel" ? qsTr("Select edges between two faces to bevel")
                                : mode === "extend" ? qsTr("Select an end of an open curve to extend it")
                                : mode === "remove" ? qsTr("A curve needs at least two points, or three when it is closed")
                                : qsTr("Point at an edge between four-sided faces to cut across it"))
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

                        ChangeCard {
                            objectName: "changeCard"
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.margins: 12
                            keyHome: viewport
                        }

                        FallCard {
                            objectName: "fallCard"
                            anchors.bottom: parent.bottom
                            anchors.left: parent.left
                            anchors.margins: 12
                            job: fallJob
                            keyHome: viewport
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

                    // Under the viewport alone, so the side panel keeps its height.
                    RecipeBoard {
                        id: recipeBoard
                        objectName: "recipeBoard"
                        Layout.fillWidth: true
                        // Some of the viewport is always left to see what it makes.
                        readonly property int most: viewColumn.height - (toolbar.visible ? toolbar.height : 0) - 96
                        readonly property int least: 132
                        Layout.preferredHeight: Math.max(least, Math.min(most, wantedHeight > 0 ? wantedHeight : Math.round(viewColumn.height * 0.5)))
                        enabled: !backend.editing
                        keyHome: viewport
                        keptHeight: memory.boardHeight
                        onHeightChosen: chosen => memory.boardHeight = Math.max(least, Math.min(most, chosen))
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
                            onMenuAsked: point => win.openCollectionMenu(point)
                            onFolderMenuAsked: (key, point) => collectionMenu.openFor(key, point)
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            color: theme.colors.selection
                        }

                        RuleList {
                            id: ruleList
                            Layout.fillWidth: true
                            visible: backend.rules.length > 0
                            keyHome: viewport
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
                            Layout.preferredHeight: Math.min(properties.implicitHeight, sideColumn.height - sideColumn.listShare - 80 - (ruleList.visible ? ruleList.implicitHeight + 8 : 0))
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
                                    onNodesAsked: index => recipeBoard.show(index)
                                    sculpt: viewport.sculpt
                                    brushes: brushNames
                                }
                            }
                        }
                    }
                }
            }

            // The timeline across the whole window, which mirrors its blocks
            // in a right-to-left language but keeps time running left to
            // right. Edit mode holds the frame still, so it is off then.
            Timeline {
                id: timeline
                objectName: "timeline"
                Layout.fillWidth: true
                enabled: !backend.editing
                keyHome: viewport
                first: backend.firstFrame
                last: backend.lastFrame
                fps: backend.fps
                frame: backend.currentFrame
                playing: backend.playing
                loop: backend.loop
                keys: backend.keyFrames
                otherKeys: backend.otherKeyFrames
                selectedKeys: win.keySelection
                ease: win.easeOf(win.keySelection, backend.keyFrames)

                onFrameRequested: frame => backend.currentFrame = frame
                onPlayToggled: backend.togglePlaying()
                onLoopToggled: backend.loop = !backend.loop
                onRangeEdited: (first, last) => backend.setFrameRange(first, last)
                onFpsEdited: fps => backend.fps = fps
                onKeySelectionRequested: frames => win.keySelection = frames.map(Number)
                onKeysMoveRequested: (delta, copy) => win.moveKeys(delta, copy)
                onKeysDeleteRequested: backend.deleteKeys(win.keySelection)
                onEaseRequested: ease => backend.setKeyEase(win.keySelection, ease)
                onCurveRequested: button => curveEditor.openOver(button)
                onRetimeRequested: retimeDialog.openAt(backend.currentFrame, win.keySelection)
            }

            StatusLine {
                Layout.fillWidth: true
                message: win.keyMessage
                hint: timeline.easeHint
                mode: viewport.mode
                axis: viewport.axis
                typed: viewport.typed
                shapeAmount: viewport.shapeAmount
                shapePieces: viewport.shapePieces
                viewMode: viewport.viewMode
                traced: viewport.tracedView
                sculpt: viewport.sculpt
                brushes: brushNames
            }
        }
    }

    AddMenu {
        id: addMenu
        objectName: "addMenu"
        rightToLeft: win.rightToLeft
        property bool wantsWords: false
        onChosen: kind => {
            // With a bone chosen, the next goes on from its end.
            if (kind === "bone" && backend.selected.kind === "bone")
                backend.addBoneAfter(backend.selectedId)
            else
                backend.add(kind, win.addPoint)
            wantsWords = kind === "text"
        }
        // New text is there to be typed over.
        onClosed: {
            if (!wantsWords || !properties.editText())
                viewport.forceActiveFocus()
            wantsWords = false
        }
    }

    CollectionMenu {
        id: collectionMenu
        objectName: "collectionMenu"
        rightToLeft: win.rightToLeft
        keyHome: viewport
        onRenameAsked: key => objectList.rename(key)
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
            else if (format === "usda")
                backend.chooseExportUsd()
            else if (format === "usdc")
                backend.chooseExportUsdc()
            else if (format === "usdz")
                backend.chooseExportUsdz()
            else
                backend.chooseExportObj()
        }
        onClosed: viewport.forceActiveFocus()
    }

    MainMenu {
        id: mainMenu
        objectName: "mainMenu"
        rightToLeft: win.rightToLeft
        keyHome: viewport
        entries: [
            { name: qsTr("New"), key: "Ctrl+N", shortcut: newKey, can: true },
            { name: qsTr("Open…"), key: "Ctrl+O", shortcut: openKey, can: true },
            { name: qsTr("Import…"), key: "Ctrl+I", shortcut: importKey, can: true },
            {},
            { name: qsTr("Save"), key: "Ctrl+S", shortcut: saveKey, can: true },
            { name: qsTr("Save as…"), key: "Ctrl+Shift+S", shortcut: saveAsKey, can: true },
            { name: qsTr("Export…"), key: "Ctrl+E", shortcut: exportKey, can: true },
            {},
            { name: qsTr("Render the picture…"), key: "F12", shortcut: renderKey, can: true },
            { name: qsTr("Render the animation…"), key: "Ctrl+F12", shortcut: animationKey, can: true },
            {},
            { name: backend.sculpting ? qsTr("Stop sculpting") : qsTr("Sculpt with brushes"), key: "Ctrl+Tab", shortcut: viewport.sculptKey, can: backend.sculpting || toolbar.editable },
            {},
            { name: qsTr("Let it fall, or be cloth…"), key: "Shift+G", shortcut: fallKey, can: backend.selectedId >= 0 && !backend.sculpting },
            {},
            { name: qsTr("Undo"), key: "Ctrl+Z", shortcut: undoKey, can: backend.canUndo },
            { name: qsTr("Redo"), key: "Ctrl+Shift+Z", shortcut: redoKey, can: backend.canRedo },
            {},
            { name: memory.toolbar ? qsTr("Hide the toolbar") : qsTr("Show the toolbar"), key: "T", shortcut: toolbarKey, can: true },
            { name: qsTr("Keys and mouse"), key: "?", shortcut: helpKey, can: true }
        ]
        // Closing can hand the keyboard to a button of a toolbar that is hidden.
        onLeft: if (!win.occupied) viewport.forceActiveFocus()
    }

    Brushes { id: brushNames }
    MainMenu {
        id: brushMenu
        objectName: "brushMenu"
        rightToLeft: win.rightToLeft
        keyHome: viewport
        entries: brushNames.list.map(one => ({ name: one.name, key: one.key, shortcut: viewport.brushKey(one.brush), can: true }))
        onLeft: if (!win.occupied) viewport.forceActiveFocus()
    }

    HelpOverlay {
        id: help
        objectName: "help"
        rightToLeft: win.rightToLeft
        onClosed: viewport.forceActiveFocus()
    }

    VariantsView {
        id: variantsView
        objectName: "variantsView"
        rightToLeft: win.rightToLeft
        canRender: win.canRender
        ruleWords: ruleList
        onTook: (name, ungrounded) => win.say(qsTr("Took \"%1\". Ctrl+Z goes back.").arg(name)
                                              + (ungrounded > 0 ? " " + qsTr("%n objects can't be taken off the ground again", "", ungrounded) : ""))
        onClosed: viewport.forceActiveFocus()
    }

    AskDialog {
        id: askDialog
        objectName: "askDialog"
        rightToLeft: win.rightToLeft
        onAsked: request => backend.askAgent(request)
        onClosed: viewport.forceActiveFocus()
    }

    RetimeDialog {
        id: retimeDialog
        objectName: "retimeDialog"
        rightToLeft: win.rightToLeft
        onDone: text => win.say(text)
        onClosed: viewport.forceActiveFocus()
    }

    // Lets things fall beside the window, on a copy of the scene. What holds an
    // agent's edit holds its result too.
    FallJob {
        id: fallJob
        objectName: "fallJob"
        scene: backend
        held: win.sceneHolder !== "" || viewport.mode !== "" || viewport.brushing
    }
    FallDialog {
        id: fallDialog
        objectName: "fallDialog"
        job: fallJob
        rightToLeft: win.rightToLeft
        onClosed: viewport.forceActiveFocus()
    }
    function letFall(asCloth) {
        if (fallJob.state === "working" || fallJob.state === "waiting")
            win.say(qsTr("Something is falling already"))
        else
            fallDialog.openFor(asCloth)
    }

    CurveEditor {
        id: curveEditor
        objectName: "curveEditor"
        strip: timeline
        rightToLeft: win.rightToLeft
        frames: win.keySelection
        ease: timeline.ease
        ready: timeline.eases.concat(timeline.otherEases)
        keyHome: viewport
        escapeTaken: win.occupied || !win.free || win.writing
    }

    // Opened from main.cpp when an earlier window left work behind.
    RecoveryDialog {
        id: recoveryDialog
        objectName: "recoveryDialog"
        rightToLeft: win.rightToLeft
        onClosed: viewport.forceActiveFocus()
    }

    DiskDialog {
        id: diskDialog
        objectName: "diskDialog"
        rightToLeft: win.rightToLeft
        fileName: backend.fileName
        onLoadChosen: backend.loadFromDisk()
        onKeepChosen: {
            backend.keepOverDisk()
            if (win.savingOver)
                win.save(win.pending)
        }
        onClosed: {
            win.savingOver = false
            win.pending = null
            viewport.forceActiveFocus()
        }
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
