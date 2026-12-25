import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Shapes

// The nodes of the recipe the selected object wears, under the viewport, which
// goes on showing what they make. They are laid out by what each is made of (see
// recipegraph.h), so there is nothing to arrange. The one chosen has its fields
// beside the board; with none chosen, the recipe's inputs are there. Every change
// is one undo step, and one that can't be made says why and changes nothing.
FocusScope {
    id: board

    property Item keyHome
    // The window's single keys wait while the board has the keyboard.
    readonly property bool holdsKeys: true
    property bool open: false
    // As high as was last asked for, 0 for as high as it comes by itself; and
    // what the line along its top is dragged to, once it is let go.
    property int keptHeight: 0
    property int draggedHeight: 0
    readonly property int wantedHeight: draggedHeight > 0 ? draggedHeight : keptHeight
    signal heightChosen(int chosen)
    // Without room for the nodes and the fields side by side they take turns:
    // Return or a click on a node shows its fields, Escape the nodes again.
    readonly property bool narrow: width < 520
    property bool paged: false
    readonly property bool onFields: narrow && paged && any
    onOnFieldsChanged: if (!onFields && open && (sheet.focused === null || inSheet(sheet.focused))) canvas.forceActiveFocus()
    function inSheet(item) {
        for (let up = item; up; up = up.parent)
            if (up === sheet)
                return true
        return false
    }
    function toFields() {
        paged = true
        if (narrow)
            backButton.forceActiveFocus()
    }
    function toNodes() {
        paged = false
        canvas.forceActiveFocus()
    }
    // Which of the object's modifiers was asked for.
    property int wanted: 0
    readonly property var modifiers: backend.selected.modifiers || []
    readonly property int index: modifiers[wanted] !== undefined && modifiers[wanted].type === "recipe" ? wanted
        : modifiers.findIndex(modifier => modifier.type === "recipe")
    readonly property int stamp: {
        void modifiers
        return open && index >= 0 ? backend.recipeStamp(backend.selectedId, index) : 0
    }
    readonly property var graph: {
        void stamp
        return open && index >= 0 ? backend.recipeGraph(backend.selectedId, index) : ({})
    }
    readonly property bool any: graph.nodes !== undefined
    readonly property var nodes: graph.nodes || []
    readonly property var lines: graph.lines || []
    property string chosen
    readonly property var byName: {
        const all = Object.create(null)
        for (const one of nodes)
            all[one.name] = one
        return all
    }
    readonly property var node: byName[chosen] !== undefined && !byName[chosen].input ? byName[chosen] : null
    property string trouble
    // Whether the person has zoomed; until then it all stays in view.
    property bool zoomed: false

    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
    readonly property int cardWidth: 136
    readonly property int cardHeight: 42
    readonly property int across: 184
    readonly property int down: 54

    visible: open
    onNodesChanged: {
        // From the nodes themselves: `node` may not have followed them yet.
        if (chosen !== "" && !nodes.some(one => one.name === chosen && !one.input))
            chosen = ""
        Qt.callLater(fit)
    }
    onChosenChanged: trouble = ""

    function show(at) {
        wanted = at
        chosen = ""
        trouble = ""
        paged = false
        open = true
        zoomed = false
        canvas.forceActiveFocus()
        Qt.callLater(fit)
    }
    function close() {
        open = false
        keyHome.forceActiveFocus()
    }
    // What a field here is typed for: by the time it is done, the board can show
    // another object's recipe, or another node, and `change` is told which it was.
    function subject(name) { return {"id": backend.selectedId, "index": index, "name": name} }
    function change(what, on) {
        const id = on ? on.id : backend.selectedId, at = on ? on.index : index
        const result = backend.changeRecipe(id, at, what)
        if (id !== backend.selectedId || at !== index)
            return !result.trouble
        trouble = result.trouble || ""
        if (trouble === "" && (what.do === "add" || what.do === "rename") && result.name)
            chosen = result.name
        return trouble === ""
    }
    function placeOf(name) {
        const one = byName[name]
        return one ? Qt.point(20 + one.column * across, 16 + one.row * down) : Qt.point(0, 0)
    }
    function colorOf(makes) {
        return makes === "mesh" ? theme.accent : makes === "places" ? theme.colors.yellow : muted
    }
    // All of it in view, though never so small that it can't be read.
    function fit() {
        if (zoomed || !open)
            return
        canvas.zoom = Math.max(0.8, Math.min(1, (canvas.width - 8) / canvas.wide, (canvas.height - 8) / canvas.high))
        canvas.contentX = Math.max(0, canvas.wide * canvas.zoom - canvas.width)
        canvas.contentY = 0
    }
    function reveal() {
        const at = placeOf(chosen), zoom = canvas.zoom
        canvas.contentX = Math.max(0, Math.min(canvas.contentX, at.x * zoom - 16))
        canvas.contentX = Math.max(canvas.contentX, (at.x + cardWidth) * zoom + 16 - canvas.width)
        canvas.contentY = Math.max(0, Math.min(canvas.contentY, at.y * zoom - 12))
        canvas.contentY = Math.max(canvas.contentY, (at.y + cardHeight) * zoom + 12 - canvas.height)
    }
    // To the nearest card that way; from nowhere, to what the recipe makes.
    function step(columns, rows) {
        const from = byName[chosen]
        if (!from) {
            chosen = graph.result || ""
            reveal()
            return
        }
        let best = null, cost = Infinity
        for (const one of nodes) {
            const x = (one.column - from.column) * columns, y = (one.row - from.row) * rows
            if (one.input || (columns !== 0 ? x <= 0 : y <= 0 || one.column !== from.column))
                continue
            const away = columns !== 0 ? x * 10 + Math.abs(one.row - from.row) : y
            if (away < cost) {
                best = one
                cost = away
            }
        }
        if (best) {
            chosen = best.name
            reveal()
        }
    }

    Rectangle {
        anchors.fill: parent
        color: theme.background
        Rectangle {
            width: parent.width
            height: 1
            color: grip.pressed || grip.containsMouse ? theme.accent : theme.colors.selection
        }
    }
    MouseArea {
        id: grip
        objectName: "recipeBoardGrip"
        width: parent.width
        height: 8
        y: -2
        z: 1
        hoverEnabled: true
        cursorShape: Qt.SplitVCursor
        property real from
        property int was
        onPressed: event => { from = mapToItem(null, 0, event.y).y; was = board.height }
        onPositionChanged: event => { if (pressed) board.draggedHeight = Math.max(1, was + from - mapToItem(null, 0, event.y).y) }
        onReleased: board.settle()
        onCanceled: board.draggedHeight = 0
        // Back to as high as it comes by itself.
        onDoubleClicked: { board.draggedHeight = 0; board.heightChosen(0) }
    }
    function settle() {
        if (draggedHeight > 0)
            heightChosen(height)
        draggedHeight = 0
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            PanelButton {
                id: backButton
                objectName: "recipeBoardBack"
                keyHome: canvas
                visible: board.onFields
                text: "‹ " + qsTr("Nodes")
                onActivated: board.toNodes()
                Keys.onEscapePressed: board.toNodes()
            }
            Label {
                objectName: "recipeBoardName"
                text: board.any ? board.graph.name : qsTr("The selected object wears no recipe")
                font.bold: true
                elide: Text.ElideRight
                Layout.maximumWidth: board.narrow ? 120 : 260
                Layout.minimumWidth: 40
                Layout.fillWidth: board.narrow
            }
            Label {
                objectName: "recipeBoardTrouble"
                Layout.fillWidth: true
                text: board.trouble
                color: theme.colors.yellow
                elide: Text.ElideRight
                font.pixelSize: 12
                HoverHandler { id: troubleHover }
                ToolTip.visible: troubleHover.hovered && truncated
                ToolTip.text: text
            }
            PanelButton {
                id: addButton
                objectName: "recipeBoardAdd"
                keyHome: canvas
                visible: !board.onFields
                enabled: board.any
                text: board.narrow ? "+" : qsTr("Add a node")
                Accessible.name: qsTr("Add a node")
                onActivated: kindMenu.popup(addButton, 0, addButton.height)
                Menu {
                    id: kindMenu
                    objectName: "recipeBoardKinds"
                    height: Math.min(implicitHeight, 420)
                    Instantiator {
                        model: backend.recipeNodeKinds
                        delegate: MenuItem {
                            required property var modelData
                            objectName: "recipeKind_" + modelData.name
                            text: modelData.name
                            height: 28
                            font.pixelSize: 12
                            ToolTip.visible: hovered
                            ToolTip.text: modelData.about
                            ToolTip.delay: 300
                            onTriggered: board.change({"do": "add", "kind": modelData.name, "node": board.chosen !== "" ? board.chosen : board.graph.result})
                        }
                        onObjectAdded: (at, item) => kindMenu.insertItem(at, item)
                        onObjectRemoved: (at, item) => kindMenu.removeItem(item)
                    }
                }
            }
            PanelButton {
                objectName: "recipeBoardInputs"
                keyHome: canvas
                enabled: board.any
                text: qsTr("Inputs")
                visible: !board.onFields
                on: board.any && !board.node && !board.narrow
                onActivated: {
                    board.chosen = ""
                    if (board.narrow)
                        board.toFields()
                }
            }
            PanelButton {
                objectName: "recipeBoardClose"
                keyHome: canvas
                text: "×"
                Accessible.name: qsTr("Close the nodes")
                onActivated: board.close()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8

            Flickable {
                id: canvas
                objectName: "recipeBoardCanvas"
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: !board.onFields
                focus: true
                clip: true
                activeFocusOnTab: true
                boundsBehavior: Flickable.StopAtBounds
                readonly property bool holdsKeys: true
                property real zoom: 1
                onWidthChanged: board.fit()
                onHeightChanged: board.fit()
                readonly property real wide: 20 + Math.max(1, board.graph.columns || 1) * board.across
                readonly property real high: 16 + Math.max(1, board.graph.rows || 1) * board.down
                contentWidth: Math.max(width, wide * zoom)
                contentHeight: Math.max(height, high * zoom)
                ScrollBar.horizontal: ScrollBar {}
                ScrollBar.vertical: ScrollBar {}

                Keys.onLeftPressed: board.step(-1, 0)
                Keys.onRightPressed: board.step(1, 0)
                Keys.onUpPressed: event => { event.accepted = event.modifiers === Qt.NoModifier; if (event.accepted) board.step(0, -1) }
                Keys.onDownPressed: event => { event.accepted = event.modifiers === Qt.NoModifier; if (event.accepted) board.step(0, 1) }
                Keys.onDeletePressed: if (board.node) board.change({"do": "remove", "node": board.chosen})
                Keys.onEscapePressed: board.chosen !== "" ? board.chosen = "" : board.close()
                Keys.onPressed: event => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && board.narrow && board.any) {
                        board.toFields()
                        event.accepted = true
                    } else if ((event.key === Qt.Key_Up || event.key === Qt.Key_Down) && event.modifiers === Qt.ControlModifier) {
                        board.draggedHeight = board.height + (event.key === Qt.Key_Up ? 24 : -24)
                        board.settle()
                        event.accepted = true
                    } else if (event.key === Qt.Key_A && event.modifiers === Qt.NoModifier) {
                        kindMenu.popup(addButton, 0, addButton.height)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Backspace && board.node) {
                        board.change({"do": "remove", "node": board.chosen})
                        event.accepted = true
                    } else if (event.key === Qt.Key_N && event.modifiers === Qt.NoModifier) {
                        board.close()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Home) {
                        board.zoomed = false
                        board.fit()
                        event.accepted = true
                    }
                }
                TapHandler {
                    onTapped: {
                        canvas.forceActiveFocus()
                        board.chosen = ""
                    }
                }
                WheelHandler {
                    acceptedModifiers: Qt.ControlModifier
                    onWheel: event => {
                        const was = canvas.zoom
                        board.zoomed = true
                        canvas.zoom = Math.max(0.3, Math.min(2, was * Math.pow(1.0015, event.angleDelta.y)))
                        canvas.contentX = Math.max(0, (canvas.contentX + event.x) * canvas.zoom / was - event.x)
                        canvas.contentY = Math.max(0, (canvas.contentY + event.y) * canvas.zoom / was - event.y)
                    }
                }

                Item {
                    scale: canvas.zoom
                    transformOrigin: Item.TopLeft

                    Repeater {
                        model: board.lines
                        delegate: Shape {
                            id: line
                            required property var modelData
                            readonly property point from: board.placeOf(modelData.from)
                            readonly property point to: board.placeOf(modelData.to)
                            readonly property var source: board.byName[modelData.from]
                            readonly property bool lit: board.chosen !== "" && (modelData.from === board.chosen || modelData.to === board.chosen)
                            readonly property real startX: from.x + board.cardWidth
                            readonly property real startY: from.y + board.cardHeight / 2
                            readonly property real endY: to.y + board.cardHeight / 2
                            preferredRendererType: Shape.CurveRenderer
                            opacity: board.chosen === "" || lit ? 0.9 : 0.3
                            ShapePath {
                                strokeWidth: line.lit ? 2 : 1.25
                                strokeColor: board.colorOf(line.source ? line.source.makes : "")
                                strokeStyle: line.modelData.number ? ShapePath.DashLine : ShapePath.SolidLine
                                dashPattern: [3, 3]
                                fillColor: "transparent"
                                startX: line.startX
                                startY: line.startY
                                PathCubic {
                                    readonly property real bend: Math.max(24, (line.to.x - line.startX) / 2)
                                    x: line.to.x
                                    y: line.endY
                                    control1X: line.startX + bend
                                    control1Y: line.startY
                                    control2X: line.to.x - bend
                                    control2Y: line.endY
                                }
                            }
                        }
                    }

                    Repeater {
                        model: board.nodes
                        delegate: Rectangle {
                            id: card
                            required property var modelData
                            readonly property bool current: modelData.name === board.chosen
                            objectName: "recipeNode_" + modelData.name
                            x: board.placeOf(modelData.name).x
                            y: board.placeOf(modelData.name).y
                            width: board.cardWidth
                            height: board.cardHeight
                            radius: Math.min(6, theme.radius)
                            color: Qt.tint(theme.background, Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, current ? 0.14 : 0.06))
                            border.width: current || modelData.result ? 2 : 1
                            border.color: current ? theme.accent : modelData.result ? theme.foreground : theme.colors.selection
                            Accessible.role: Accessible.Button
                            Accessible.name: modelData.name

                            Rectangle {
                                x: 6
                                anchors.verticalCenter: parent.verticalCenter
                                width: 4
                                height: parent.height - 14
                                radius: 2
                                color: board.colorOf(card.modelData.makes)
                            }
                            Column {
                                anchors.fill: parent
                                anchors.leftMargin: 16
                                anchors.rightMargin: 6
                                anchors.topMargin: 5
                                Label {
                                    width: parent.width
                                    text: card.modelData.name.replace(/_/g, " ")
                                    elide: Text.ElideRight
                                    font.pixelSize: 12
                                    font.bold: true
                                }
                                Label {
                                    width: parent.width
                                    text: card.modelData.name === "base" ? qsTr("the object's own mesh") : card.modelData.input ? qsTr("another object")
                                        : card.modelData.kind + (card.modelData.result ? " · " + qsTr("result") : "") + (card.modelData.shown && !card.modelData.result ? " · " + qsTr("shown") : "")
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    color: board.muted
                                }
                            }
                            TapHandler {
                                gesturePolicy: TapHandler.ReleaseWithinBounds
                                onTapped: {
                                    canvas.forceActiveFocus()
                                    board.chosen = card.modelData.input ? "" : card.modelData.name
                                    if (board.narrow)
                                        board.toFields()
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                visible: !board.narrow
                Layout.preferredWidth: 1
                Layout.fillHeight: true
                color: theme.colors.selection
            }

            Flickable {
                id: sheet
                objectName: "recipeBoardSheet"
                // What the keyboard moves to by Tab comes into view.
                readonly property Item focused: Window.activeFocusItem
                onFocusedChanged: {
                    let up = focused
                    while (up && up !== pages)
                        up = up.parent
                    if (!up)
                        return
                    const top = focused.mapToItem(pages, 0, 0).y
                    contentY = Math.max(0, Math.min(contentHeight - height, top - 8, Math.max(contentY, top + focused.height + 8 - height)))
                }
                Layout.preferredWidth: 288
                Layout.fillWidth: board.narrow
                Layout.fillHeight: true
                visible: board.any && (!board.narrow || board.onFields)
                clip: true
                contentWidth: width
                contentHeight: pages.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { id: sheetBar }

                ColumnLayout {
                    id: pages
                    width: sheet.width - (sheetBar.visible ? sheetBar.width : 0)
                    RecipeNodeSheet {
                        Layout.fillWidth: true
                        visible: board.node !== null
                        board: board
                        keyHome: board.onFields ? backButton : canvas
                    }
                    RecipeInputSheet {
                        Layout.fillWidth: true
                        visible: board.node === null
                        board: board
                        keyHome: board.onFields ? backButton : canvas
                    }
                }
            }
        }
    }
}
