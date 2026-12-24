import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// What the scene keeps (see rules.h), broken ones first: a mark that is full
// and in the accent for a broken one, and what it says. A click selects what
// it is about. The lock has agents' edits that break it refused, and the
// cross ends it. It takes the height of its rows, up to five.
Item {
    id: rules

    property Item keyHome
    implicitHeight: heading.height + 4 + Math.min(list.contentHeight, 5 * 28)

    // Broken first, each in the order it was made.
    readonly property var ordered: backend.rules.filter(r => r.checked && !r.ok).concat(backend.rules.filter(r => !r.checked || r.ok))

    function number(value) { return Number(value).toLocaleString(Qt.locale(), "g", 5) }
    function amountText(amount) {
        const [is, min, max] = amount
        if (is !== undefined && is !== null)
            return number(is)
        if (min === undefined || min === null)
            return qsTr("at most %1").arg(number(max))
        if (max === undefined || max === null)
            return qsTr("at least %1").arg(number(min))
        return qsTr("%1 to %2").arg(number(min)).arg(number(max))
    }
    // Whole sentences, so each language can order the words its own way.
    function says(rule) {
        const name = rule.object === "" ? qsTr("(removed)") : rule.many ? qsTr("All in %1").arg(rule.object.split(" / ").pop()) : rule.object
        const other = rule.with === "" ? qsTr("(removed)") : rule.with
        const amount = amountText(rule.amount)
        switch (rule.kind) {
        case "restsOn": return qsTr("%1 rests on %2").arg(name).arg(other)
        case "onFloor": return qsTr("%1 is on the floor").arg(name)
        case "touches": return qsTr("%1 touches %2").arg(name).arg(other)
        case "apart": return rule.clear ? qsTr("%1 is clear of everything").arg(name) : qsTr("%1 is clear of %2").arg(name).arg(other)
        case "size": return qsTr("%1 is %2 along %3").arg(name).arg(amount).arg(rule.axis.toUpperCase())
        case "top": return qsTr("The top of %1 is at %2").arg(name).arg(amount)
        case "gap": return qsTr("%1 is %2 from %3").arg(name).arg(amount).arg(other)
        case "place": return qsTr("%1 stays where it is").arg(name)
        case "accept": return rule.whole ? qsTr("The scene is meant as it is") : qsTr("%1 is meant as it is").arg(name)
        case "inView": return qsTr("%1 is in the camera's view").arg(name)
        }
        return rule.kind
    }

    Label {
        id: heading
        objectName: "rulesHeading"
        anchors.left: parent.left
        text: backend.brokenRules > 0 ? qsTr("Rules: %Ln broken", "", backend.brokenRules)
            : backend.rules.some(r => !r.checked) ? qsTr("Rules: not checked") : qsTr("Rules")
        font.bold: true
        color: backend.brokenRules > 0 ? theme.accent : theme.foreground
    }
    ListView {
        id: list
        anchors.top: heading.bottom
        anchors.topMargin: 4
        anchors.bottom: parent.bottom
        width: parent.width
        clip: true
        model: rules.ordered
        boundsBehavior: Flickable.StopAtBounds
        // There only when there is more to see, as it would take the clicks
        // meant for the crosses.
        readonly property bool scrolls: contentHeight > height + 1
        ScrollBar.vertical: ScrollBar { id: bar; visible: list.scrolls; enabled: list.scrolls }
        delegate: Item {
            id: row
            required property var modelData
            required property int index
            readonly property bool broken: modelData.checked && !modelData.ok
            objectName: "rule" + index
            width: list.width - (list.scrolls ? bar.width : 0)
            height: 28

            Rectangle {
                id: mark
                anchors.left: parent.left
                anchors.leftMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                width: 8
                height: 8
                radius: 4
                color: row.broken ? theme.accent : "transparent"
                border.color: row.broken ? theme.accent : theme.foreground
                opacity: row.broken ? 1 : 0.5
            }
            Label {
                objectName: "ruleText" + row.index
                anchors.left: mark.right
                // Over the lock's and the cross's room while neither shows.
                anchors.right: hover.hovered || row.modelData.must ? lock.left : parent.right
                anchors.leftMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                text: row.broken && row.modelData.now !== undefined && row.modelData.kind !== "place"
                    ? qsTr("%1, now %2").arg(rules.says(row.modelData)).arg(rules.number(row.modelData.now)) : rules.says(row.modelData)
                font.pixelSize: 12
                font.bold: row.broken
                color: theme.foreground
                opacity: row.modelData.checked ? 1 : 0.5
                ToolTip.text: text + (row.modelData.checked ? "" : "\n" + qsTr("Not checked: the rules take in more than 1,000 objects.")) + (row.modelData.note ? "\n" + row.modelData.note : "")
                ToolTip.visible: hover.hovered && (truncated || !row.modelData.checked || !!row.modelData.note)
                ToolTip.delay: 600
            }
            HoverHandler { id: hover }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (rules.keyHome)
                        rules.keyHome.forceActiveFocus()
                    if (row.modelData.id >= 0)
                        backend.select(row.modelData.id)
                }
            }
            Canvas {
                id: lock
                objectName: "ruleLock" + row.index
                anchors.right: cross.left
                anchors.verticalCenter: parent.verticalCenter
                width: 20
                height: 20
                opacity: row.modelData.must ? 0.9 : hover.hovered ? 0.4 : 0
                readonly property bool shut: row.modelData.must
                readonly property color ink: theme.foreground
                onShutChanged: requestPaint()
                onInkChanged: requestPaint()
                onPaint: {
                    const g = getContext("2d")
                    g.reset()
                    g.strokeStyle = ink
                    g.fillStyle = ink
                    g.lineWidth = 1.5
                    // The bow, lifted out on one side while it is open.
                    g.beginPath()
                    g.moveTo(7, 10)
                    g.lineTo(7, shut ? 7 : 5)
                    g.arc(10, shut ? 7 : 5, 3, Math.PI, 0)
                    if (shut)
                        g.lineTo(13, 10)
                    g.stroke()
                    g.fillRect(5, 10, 10, 6)
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: backend.setRuleMust(row.modelData.key, !row.modelData.must)
                }
            }
            Label {
                id: cross
                objectName: "ruleRemove" + row.index
                anchors.right: parent.right
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                width: 20
                horizontalAlignment: Text.AlignHCenter
                text: "×"
                color: theme.foreground
                opacity: hover.hovered ? 0.7 : 0
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: backend.removeRule(row.modelData.key)
                }
            }
        }
    }
}
