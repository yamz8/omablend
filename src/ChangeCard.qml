import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// What an agent, or another program, did to the scene since the person last
// worked on it: how many objects came, went or changed, which ones, and the
// way to see the scene as it was. The viewport outlines the same objects in
// the same colours.
Rectangle {
    id: card

    property Item keyHome
    readonly property var change: backend.change
    readonly property bool shown: change.items !== undefined
    readonly property bool before: shown && change.before
    // Rows for this many, and a line for the rest.
    readonly property int most: 6
    readonly property var items: shown ? change.items.slice(0, most) : []
    readonly property int count: shown ? change.added + change.removed + change.changed : 0
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    // The same in the pictures of a change; see changepicture.cpp.
    function colorOf(how) { return how === "added" ? "#9ece6a" : how === "removed" ? "#f7768e" : "#e0af68" }
    function deed(name) {
        switch (name) {
        case "moved": return qsTr("moved")
        case "turned": return qsTr("turned")
        case "scaled": return qsTr("scaled")
        case "reshaped": return qsTr("reshaped")
        case "renamed": return qsTr("renamed")
        case "recoloured": return qsTr("recoloured")
        case "changed the material of": case "changed the texture of": return qsTr("material")
        case "showed": return qsTr("shown")
        case "hid": return qsTr("hidden")
        case "changed the light of": return qsTr("light")
        case "changed the lens of": return qsTr("lens")
        case "relinked": return qsTr("new parent")
        case "regrouped": return qsTr("new collection")
        case "changed the modifiers of": return qsTr("modifiers")
        case "changed the animation of": return qsTr("animation")
        }
        return qsTr("changed")
    }
    function deeds(item) {
        if (item.how === "added")
            return qsTr("added")
        if (item.how === "removed")
            return qsTr("removed")
        return item.deeds.map(deed).filter((d, i, all) => all.indexOf(d) === i).join(", ")
    }
    readonly property string others: {
        if (!shown)
            return ""
        const parts = []
        if (change.settings)
            parts.push(qsTr("the scene's settings"))
        if (change.groups)
            parts.push(qsTr("collections"))
        if (change.rules)
            parts.push(qsTr("rules"))
        return parts.join(", ")
    }

    visible: shown
    width: 260
    height: column.implicitHeight + 20
    radius: 4
    color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.92)
    border.width: 1
    border.color: before ? theme.accent : theme.colors.selection

    // The view behind has none of what is done here.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: event => event.accepted = true
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 4

        Label {
            objectName: "changeHeading"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.bold: true
            color: card.before ? theme.accent : theme.foreground
            text: card.before ? qsTr("As it was before the change") : card.shown && card.change.file ? qsTr("Changed in the file") : qsTr("Changed by an agent")
        }
        Repeater {
            model: card.items
            delegate: Item {
                id: row
                required property var modelData
                required property int index
                objectName: "changeItem" + index
                Layout.fillWidth: true
                implicitHeight: 22
                Rectangle {
                    id: mark
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    width: 8
                    height: 8
                    radius: 2
                    color: card.colorOf(row.modelData.how)
                }
                Label {
                    id: name
                    anchors.left: mark.right
                    anchors.leftMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width * 0.55)
                    elide: Text.ElideRight
                    font.pixelSize: 12
                    text: row.modelData.name
                }
                Label {
                    anchors.left: name.right
                    anchors.right: parent.right
                    anchors.leftMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    font.pixelSize: 12
                    color: card.muted
                    text: card.deeds(row.modelData)
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (card.keyHome)
                            card.keyHome.forceActiveFocus()
                        if (backend.get(row.modelData.id).name !== undefined)
                            backend.select(row.modelData.id)
                    }
                }
            }
        }
        Label {
            objectName: "changeMore"
            visible: card.count > card.items.length
            font.pixelSize: 12
            color: card.muted
            text: qsTr("and %Ln more", "", card.count - card.items.length)
        }
        Label {
            visible: card.others !== ""
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.pixelSize: 12
            color: card.muted
            text: qsTr("Also changed: %1").arg(card.others)
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 16
            component Choice: Label {
                id: choice
                property string key
                signal chosen
                font.pixelSize: 12
                font.underline: over.containsMouse
                color: theme.foreground
                MouseArea {
                    id: over
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (card.keyHome)
                            card.keyHome.forceActiveFocus()
                        choice.chosen()
                    }
                }
            }
            Choice {
                objectName: "changeToggle"
                text: card.before ? qsTr("B  See the change") : qsTr("B  See it before")
                onChosen: backend.toggleChange()
            }
            Choice {
                objectName: "changeDismiss"
                text: card.before ? qsTr("Shift+B  Keep it so") : qsTr("Shift+B  Dismiss")
                onChosen: backend.dismissChange()
            }
        }
    }
}
