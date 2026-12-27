import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Letting the selection fall, or be cloth: the choices that matter of the
// simulate, drape and cloth operations, with what is mostly meant filled in.
// The work itself is a FallJob's, told about by FallCard; this only asks.
Popup {
    id: dialog

    property var job
    property bool rightToLeft: false
    // "simulate", or cloth that falls and stays ("drape") or moves ("cloth").
    property bool cloth: false
    readonly property bool moves: stays.kept === 1
    property string problem: ""
    // What it is about, from when it opened: ids, and names to say.
    property var ids: []
    property var names: []
    // Everything else seen with a surface: {id, name}. And those ticked.
    property var others: []
    property var ticked: []
    // The points selected in edit mode, by number.
    property var points: []
    readonly property string kind: !cloth ? "simulate" : moves ? "cloth" : "drape"

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(400, parent ? parent.width - 24 : 400)
    // In a low window the choices scroll, and the button stays.
    height: Math.min(implicitHeight, parent ? parent.height - 24 : implicitHeight)
    modal: true
    dim: false
    focus: true
    padding: 20
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    // As RetimeDialog's.
    property bool active: false
    onAboutToShow: active = true
    onAboutToHide: active = false
    onOpened: start.forceActiveFocus()

    FallWords { id: words }

    function openFor(asCloth) {
        const chosen = backend.fallChoices()
        ids = chosen.ids
        names = chosen.names
        others = chosen.others
        points = chosen.points
        ticked = []
        cloth = asCloth
        problem = ""
        only.checked = false
        from.text = String(backend.firstFrame)
        to.text = String(backend.lastFrame)
        pins.kept = points.length > 0 ? 3 : 0
        open()
    }
    function apply() {
        const choices = { kind: kind, ids: ids, made: cloth ? cloths.currentValue : stuffs.currentValue }
        if (kind !== "drape") {
            if (isNaN(from.number()) || isNaN(to.number())) {
                problem = qsTr("Type a whole number in every field")
                return
            }
            if (to.number() <= from.number()) {
                problem = qsTr("The last frame must come after the first")
                return
            }
            choices.from = from.number()
            choices.to = to.number()
        }
        if (only.checked)
            choices.hits = ticked
        if (cloth) {
            choices.detail = [25, moves ? 40 : 60, 90][fineness.kept]
            if (pins.kept === 3)
                choices.pins = points
            else if (pins.kept > 0)
                choices.pins = pins.kept === 1 ? "edge" : "corners"
            if (moves && blows.kept > 0) {
                const strength = [2, 5, 10][blows.kept - 1]
                choices.wind = [Qt.vector3d(strength, 0, 0), Qt.vector3d(-strength, 0, 0), Qt.vector3d(0, 0, strength), Qt.vector3d(0, 0, -strength)][way.kept]
            }
        }
        // The points are taken down; editing would keep the result waiting.
        backend.setEditing(false)
        if (job.begin(choices))
            close()
        else
            problem = qsTr("Nothing here can fall just now")
    }

    component Word: Label {
        font.pixelSize: 13
        horizontalAlignment: Text.AlignLeft
        Layout.maximumWidth: 130
        wrapMode: Text.Wrap
    }
    component Pick: ComboBox {
        Layout.fillWidth: true
        implicitHeight: 34
        font.pixelSize: 13
        textRole: "text"
        valueRole: "value"
        // What was chosen: a list made again, as when the language changes,
        // would go back to its first.
        property int kept: 0
        currentIndex: kept
        onKeptChanged: currentIndex = kept
        onActivated: index => kept = index
        onModelChanged: Qt.callLater(() => currentIndex = kept)
    }
    component WholeField: TextField {
        implicitWidth: 72
        implicitHeight: 32
        topPadding: 4
        bottomPadding: 4
        font.pixelSize: 13
        horizontalAlignment: TextInput.AlignHCenter
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        selectByMouse: true
        maximumLength: 8
        // The frames a scene can have.
        validator: IntValidator { bottom: 0; top: 100000 }
        background: Rectangle {
            radius: Math.min(4, theme.radius)
            color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.06)
            border.width: 1
            border.color: parent.activeFocus ? theme.accent : theme.colors.selection
        }
        onActiveFocusChanged: if (activeFocus) selectAll()
        Keys.onReturnPressed: dialog.apply()
        Keys.onEnterPressed: dialog.apply()
        function number() { return acceptableInput ? parseInt(text) : NaN }
    }

    contentItem: ColumnLayout {
        spacing: 10
        LayoutMirroring.enabled: dialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            RadioButton {
                objectName: "fallSolid"
                checked: !dialog.cloth
                text: qsTr("Let it fall")
                onClicked: dialog.cloth = false
            }
            RadioButton {
                objectName: "fallCloth"
                checked: dialog.cloth
                text: qsTr("Make it cloth")
                onClicked: dialog.cloth = true
            }
        }
        Label {
            objectName: "fallNames"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
            font.bold: true
            text: words.some(dialog.names)
        }
        Flickable {
            id: scroller
            objectName: "fallScroller"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: form.implicitHeight
            Layout.minimumHeight: 60
            contentHeight: form.implicitHeight
            clip: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: scroller.contentHeight > scroller.height + 0.5 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            // Whatever has the keyboard is in sight.
            readonly property Item focused: dialog.active ? Window.activeFocusItem : null
            onFocusedChanged: {
                let up = focused
                while (up && up !== form)
                    up = up.parent
                if (!up)
                    return
                const top = focused.mapToItem(form, 0, 0).y
                contentY = Math.max(0, Math.min(Math.max(contentY, top + focused.height + 4 - height), top - 4))
            }
            ColumnLayout {
                id: form
                width: scroller.width - (scroller.contentHeight > scroller.height + 0.5 ? 14 : 0)
                spacing: 10
                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: 12
                    rowSpacing: 8

                    Word { visible: dialog.cloth; text: qsTr("It") }
                    Pick {
                        id: stays
                        objectName: "fallMoves"
                        visible: dialog.cloth
                        Accessible.name: qsTr("It")
                        model: [{ text: qsTr("falls and stays so"), value: false }, { text: qsTr("moves over the frames"), value: true }]
                    }

                    Word { text: qsTr("Made of") }
                    Pick {
                        id: stuffs
                        objectName: "fallStuff"
                        visible: !dialog.cloth
                        Accessible.name: qsTr("Made of")
                        model: [{ text: qsTr("Wood"), value: "wood" }, { text: qsTr("Metal"), value: "metal" }, { text: qsTr("Stone"), value: "stone" },
                            { text: qsTr("Glass"), value: "glass" }, { text: qsTr("Plastic"), value: "plastic" }, { text: qsTr("Rubber"), value: "rubber" },
                            { text: qsTr("Ice"), value: "ice" }, { text: qsTr("Foam"), value: "foam" }]
                    }
                    Pick {
                        id: cloths
                        objectName: "fallFabric"
                        visible: dialog.cloth
                        Accessible.name: qsTr("Made of")
                        model: [{ text: qsTr("Cotton"), value: "cotton" }, { text: qsTr("Silk"), value: "silk" }, { text: qsTr("Wool"), value: "wool" },
                            { text: qsTr("Denim"), value: "denim" }, { text: qsTr("Leather"), value: "leather" }, { text: qsTr("Rubber"), value: "rubber" }]
                    }

                    Word { visible: dialog.cloth; text: qsTr("Held by") }
                    Pick {
                        id: pins
                        objectName: "fallPins"
                        visible: dialog.cloth
                        Accessible.name: qsTr("Held by")
                        model: [{ text: qsTr("nothing"), value: "" }, { text: qsTr("one edge"), value: "edge" }, { text: qsTr("its corners"), value: "corners" }]
                            .concat(dialog.points.length > 0 ? [{ text: qsTr("the points selected"), value: "points" }] : [])
                    }

                    Word { visible: dialog.cloth && dialog.moves; text: qsTr("Wind") }
                    RowLayout {
                        visible: dialog.cloth && dialog.moves
                        Layout.fillWidth: true
                        Pick {
                            id: blows
                            objectName: "fallWind"
                            Accessible.name: qsTr("Wind")
                            model: [{ text: qsTr("none") }, { text: qsTr("a breeze") }, { text: qsTr("fresh") }, { text: qsTr("strong") }]
                        }
                        Pick {
                            id: way
                            objectName: "fallWindWay"
                            enabled: blows.kept > 0
                            Accessible.name: qsTr("The way the wind blows")
                            model: [{ text: qsTr("along X") }, { text: qsTr("against X") }, { text: qsTr("along Z") }, { text: qsTr("against Z") }]
                        }
                    }

                    Word { visible: dialog.cloth; text: qsTr("Folds") }
                    Pick {
                        id: fineness
                        objectName: "fallDetail"
                        visible: dialog.cloth
                        Accessible.name: qsTr("Folds")
                        kept: 1
                        model: [{ text: qsTr("coarse, and quick") }, { text: qsTr("as is usual") }, { text: qsTr("fine, and slow") }]
                    }

                    Word { visible: dialog.kind !== "drape"; text: qsTr("Frames") }
                    RowLayout {
                        visible: dialog.kind !== "drape"
                        WholeField { id: from; objectName: "fallFrom"; Accessible.name: qsTr("From frame") }
                        Label { text: "–" }
                        WholeField { id: to; objectName: "fallTo"; Accessible.name: qsTr("To frame") }
                    }
                }
                CheckBox {
                    id: only
                    objectName: "fallOnly"
                    Layout.fillWidth: true
                    enabled: dialog.others.length > 0
                    text: qsTr("It lands only on what I choose")
                }
                ListView {
                    objectName: "fallOthers"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(4, count) * 30
                    visible: only.checked
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    model: only.checked ? dialog.others : []
                    delegate: CheckBox {
                        required property var modelData
                        required property int index
                        objectName: "fallOther" + index
                        width: ListView.view.width
                        height: 30
                        topPadding: 0
                        bottomPadding: 0
                        font.pixelSize: 13
                        text: modelData.name
                        checked: dialog.ticked.includes(modelData.id)
                        onToggled: dialog.ticked = checked ? dialog.ticked.concat(modelData.id) : dialog.ticked.filter(id => id !== modelData.id)
                    }
                }
            }
        }
        Label {
            objectName: "fallProblem"
            Layout.fillWidth: true
            visible: dialog.problem !== ""
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            text: dialog.problem
            color: theme.accent
        }
        Button {
            id: start
            objectName: "fallStart"
            Layout.alignment: Qt.AlignRight
            highlighted: true
            Material.roundedScale: theme.radius
            onClicked: dialog.apply()
            Keys.onReturnPressed: dialog.apply()
            Keys.onEnterPressed: dialog.apply()
            contentItem: Label {
                text: dialog.cloth ? qsTr("Make it cloth") : qsTr("Let it fall")
                color: theme.accentForeground
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
    }
}
