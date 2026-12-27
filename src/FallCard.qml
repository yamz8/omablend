import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The work of a FallJob beside the scene: how far it is, with a stop, and then
// what came of it. The window is the person's meanwhile, so this takes no
// keys but its buttons'.
Rectangle {
    id: card

    property var job
    property Item keyHome
    readonly property string stage: job ? job.state : ""
    readonly property bool busy: stage === "working" || stage === "waiting"
    readonly property var outcome: stage === "done" ? words.outcome(job.kind, job.result) : { heading: "", notes: [] }
    readonly property color muted: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)

    FallWords { id: words }

    visible: stage !== ""
    width: 260
    height: column.implicitHeight + 20
    radius: 4
    color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.92)
    border.width: 1
    border.color: theme.colors.selection
    Accessible.role: Accessible.Grouping
    Accessible.name: heading.text

    // The view behind has none of what is done here.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: event => event.accepted = true
    }

    component Choice: Button {
        flat: true
        implicitHeight: 28
        topInset: 0
        bottomInset: 0
        padding: 8
        topPadding: 0
        bottomPadding: 0
        font.pixelSize: 12
        font.capitalization: Font.MixedCase
        Material.roundedScale: theme.radius
        Material.foreground: theme.foreground
        // The keyboard stays the view's, unless it came here by Tab.
        focusPolicy: Qt.TabFocus
        // The window reads this to keep its single keys off.
        readonly property bool holdsKeys: true
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
        function leave() { if (activeFocus && card.keyHome) card.keyHome.forceActiveFocus() }
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 6

        Label {
            id: heading
            objectName: "fallHeading"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.bold: true
            text: card.stage === "working" ? (card.job.kind === "simulate" ? qsTr("Letting it fall…") : qsTr("Working out the cloth…"))
                : card.stage === "waiting" ? qsTr("Ready when you are done")
                : card.stage === "done" ? card.outcome.heading
                : card.stage === "dropped" ? qsTr("Not put in") : qsTr("That can't be done")
        }
        ProgressBar {
            objectName: "fallProgress"
            Layout.fillWidth: true
            visible: card.stage === "working"
            value: card.job ? card.job.progress : 0
            Accessible.name: heading.text
        }
        component Line: Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.pixelSize: 12
        }
        Line {
            objectName: "fallTrouble"
            visible: text !== ""
            text: card.stage === "failed" || card.stage === "dropped" ? words.trouble(card.job.trouble)
                : card.stage === "waiting" ? qsTr("The result goes in when nothing else holds the scene.") : ""
        }
        Line {
            objectName: "fallStale"
            visible: card.stage === "done" && card.job.stale
            color: theme.accent
            text: qsTr("What it lands on, or the timing, was changed meanwhile, so it may not fit any more.")
        }
        Repeater {
            model: card.outcome.notes.slice(0, 5)
            delegate: Line {
                required property string modelData
                required property int index
                objectName: "fallNote" + index
                color: card.muted
                text: modelData
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: -8
            spacing: 4
            Choice {
                objectName: "fallStop"
                visible: card.busy
                text: qsTr("Stop")
                onClicked: { leave(); card.job.stop() }
            }
            Choice {
                objectName: "fallAgain"
                visible: card.stage !== "" && !card.busy
                text: qsTr("Again")
                onClicked: { leave(); if (!card.job.again()) card.job.dismiss() }
            }
            Choice {
                objectName: "fallDismiss"
                visible: card.stage !== "" && !card.busy
                text: qsTr("Dismiss")
                onClicked: { leave(); card.job.dismiss() }
            }
        }
    }
}
