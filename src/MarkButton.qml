import QtQuick
import QtQuick.Controls

// A small square button with a drawn icon, reached by Tab alone: a click
// leaves the keyboard where it was. Not checkable, so `on` stays bound to the
// property it shows. The timeline's, and the curve editor's over it.
Button {
    id: button
    // The window reads this to keep its single keys off.
    readonly property bool holdsKeys: true
    property string glyph: ""
    property bool on: false
    property string tip

    focusPolicy: Qt.TabFocus
    implicitWidth: 26
    implicitHeight: 26
    // Material pads its buttons on each side by name, which a plain
    // `padding` doesn't reach; that leaves the icon no room at all.
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    Accessible.name: tip
    ToolTip.text: tip
    ToolTip.visible: hovered && tip !== ""
    ToolTip.delay: 600
    contentItem: Canvas {
        id: drawing
        readonly property color ink: !button.enabled ? Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                                   : button.on ? theme.accentForeground : theme.foreground
        onInkChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Connections {
            target: button
            function onGlyphChanged() { drawing.requestPaint() }
        }
        onPaint: {
            const g = getContext("2d")
            const w = width, h = height
            g.reset()
            g.strokeStyle = ink
            g.fillStyle = ink
            g.lineWidth = 1.5
            g.lineJoin = "round"
            g.lineCap = "round"
            const cx = w / 2, cy = h / 2
            g.beginPath()
            if (button.glyph === "play") {
                g.moveTo(cx - 4, cy - 5.5); g.lineTo(cx + 5.5, cy); g.lineTo(cx - 4, cy + 5.5)
                g.closePath()
                g.fill()
            } else if (button.glyph === "pause") {
                g.rect(cx - 4.5, cy - 5, 3, 10)
                g.rect(cx + 1.5, cy - 5, 3, 10)
                g.fill()
            } else if (button.glyph === "loop") {
                // A circle of arrows: an arc and its arrowhead.
                g.arc(cx, cy, 5.5, -Math.PI * 0.35, Math.PI * 1.45)
                g.stroke()
                g.beginPath()
                const ax = cx + 5.5 * Math.cos(-Math.PI * 0.35), ay = cy + 5.5 * Math.sin(-Math.PI * 0.35)
                g.moveTo(ax - 3.5, ay - 1.5); g.lineTo(ax + 0.5, ay + 0.5); g.lineTo(ax + 0.5, ay - 4)
                g.stroke()
            } else if (button.glyph === "constant") {
                g.moveTo(cx - 6, cy + 4); g.lineTo(cx, cy + 4); g.lineTo(cx, cy - 4); g.lineTo(cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "linear") {
                g.moveTo(cx - 6, cy + 4); g.lineTo(cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "smooth") {
                g.moveTo(cx - 6, cy + 4)
                g.bezierCurveTo(cx - 1, cy + 4, cx + 1, cy - 4, cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "through") {
                // Past a key on the way, without stopping at it.
                g.moveTo(cx - 6, cy + 5)
                g.bezierCurveTo(cx - 3, cy + 4, cx - 3, cy + 1, cx, cy)
                g.bezierCurveTo(cx + 3, cy - 1, cx + 3, cy - 4, cx + 6, cy - 5)
                g.stroke()
                g.beginPath()
                g.arc(cx, cy, 2, 0, Math.PI * 2)
                g.fill()
            } else if (button.glyph === "easeIn") {
                g.moveTo(cx - 6, cy + 4)
                g.quadraticCurveTo(cx + 2, cy + 4, cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "easeOut") {
                g.moveTo(cx - 6, cy + 4)
                g.quadraticCurveTo(cx - 2, cy - 4, cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "overshoot") {
                g.moveTo(cx - 6, cy + 5)
                g.bezierCurveTo(cx - 2, cy - 9, cx + 1, cy - 6, cx + 6, cy - 2)
                g.stroke()
            } else if (button.glyph === "bounce") {
                g.moveTo(cx - 6, cy + 5)
                g.quadraticCurveTo(cx - 3, cy + 4, cx - 2, cy - 4)
                g.quadraticCurveTo(cx + 0.5, cy + 3, cx + 3, cy - 4)
                g.quadraticCurveTo(cx + 4.5, cy - 1, cx + 6, cy - 4)
                g.stroke()
            } else if (button.glyph === "anticipate") {
                g.moveTo(cx - 6, cy + 2)
                g.bezierCurveTo(cx - 1, cy + 6, cx + 2, cy + 9, cx + 6, cy - 5)
                g.stroke()
            } else if (button.glyph === "anticipateOvershoot") {
                g.moveTo(cx - 6, cy + 3)
                g.bezierCurveTo(cx, cy + 13, cx, cy - 13, cx + 6, cy - 3)
                g.stroke()
            } else if (button.glyph === "elastic") {
                g.moveTo(cx - 6, cy + 5)
                g.bezierCurveTo(cx - 4, cy - 10, cx - 2.5, cy - 6, cx - 1, cy - 1)
                g.bezierCurveTo(cx + 0.5, cy + 2, cx + 1.5, cy - 4, cx + 3, cy - 3)
                g.lineTo(cx + 6, cy - 2.5)
                g.stroke()
            } else if (button.glyph.startsWith("[")) {
                // The curve itself, made as low as it takes to be seen whole.
                const [x1, y1, x2, y2] = JSON.parse(button.glyph)
                const at = (a, b, s) => 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s
                const spots = []
                for (let i = 0; i <= 24; ++i)
                    spots.push([at(x1, x2, i / 24), at(y1, y2, i / 24)])
                const low = Math.min(...spots.map(one => one[1])), high = Math.max(...spots.map(one => one[1]))
                spots.forEach((one, i) => {
                    const x = cx - 6 + 12 * one[0], y = cy + 5 - 10 * (one[1] - low) / (high - low)
                    i === 0 ? g.moveTo(x, y) : g.lineTo(x, y)
                })
                g.stroke()
            } else if (button.glyph === "curve") {
                // A curve and the two handles that shape it.
                g.moveTo(cx - 6, cy + 5)
                g.bezierCurveTo(cx + 1, cy + 5, cx - 1, cy - 5, cx + 6, cy - 5)
                g.stroke()
                g.beginPath()
                g.arc(cx + 3.5, cy + 4, 1.8, 0, Math.PI * 2)
                g.arc(cx - 3.5, cy - 4, 1.8, 0, Math.PI * 2)
                g.fill()
            } else if (button.glyph === "retime") {
                // Two frames with the time between them pulled out.
                g.moveTo(cx - 6, cy - 5); g.lineTo(cx - 6, cy + 5)
                g.moveTo(cx + 6, cy - 5); g.lineTo(cx + 6, cy + 5)
                g.moveTo(cx - 3.5, cy); g.lineTo(cx + 3.5, cy)
                g.moveTo(cx - 1.5, cy - 2); g.lineTo(cx - 3.5, cy); g.lineTo(cx - 1.5, cy + 2)
                g.moveTo(cx + 1.5, cy - 2); g.lineTo(cx + 3.5, cy); g.lineTo(cx + 1.5, cy + 2)
                g.stroke()
            } else if (button.glyph === "delete") {
                // A key's diamond, struck through.
                g.moveTo(cx, cy - 5); g.lineTo(cx + 5, cy); g.lineTo(cx, cy + 5); g.lineTo(cx - 5, cy)
                g.closePath()
                g.stroke()
                g.beginPath()
                g.moveTo(cx - 6, cy + 6); g.lineTo(cx + 6, cy - 6)
                g.stroke()
            }
        }
    }
    background: Rectangle {
        radius: Math.min(4, theme.radius)
        color: button.on ? theme.accent
            : Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, button.down ? 0.14 : 0.06)
        border.width: 1
        border.color: button.activeFocus ? theme.accent : theme.colors.selection
    }
    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()
}
