import QtQuick

// A small outline of a primitive, so the list and the add menu tell a cube
// from a cylinder at a glance without words.
Canvas {
    id: mark

    property string kind
    property color color: theme.foreground

    implicitWidth: 16
    implicitHeight: 16

    onKindChanged: requestPaint()
    onColorChanged: requestPaint()

    onPaint: {
        const g = getContext("2d")
        const w = width, h = height
        g.reset()
        g.strokeStyle = color
        g.fillStyle = Qt.rgba(color.r, color.g, color.b, 0.25)
        g.lineWidth = 1.5
        g.lineJoin = "round"
        g.beginPath()
        if (kind === "cube") {
            // A box seen from above a corner: the front face and its top.
            g.moveTo(w * .15, h * .35); g.lineTo(w * .5, h * .15); g.lineTo(w * .85, h * .35)
            g.lineTo(w * .85, h * .75); g.lineTo(w * .5, h * .92); g.lineTo(w * .15, h * .75)
            g.closePath()
            g.moveTo(w * .15, h * .35); g.lineTo(w * .5, h * .55); g.lineTo(w * .85, h * .35)
            g.moveTo(w * .5, h * .55); g.lineTo(w * .5, h * .92)
        } else if (kind === "sphere") {
            g.arc(w / 2, h / 2, w * .4, 0, Math.PI * 2)
            g.moveTo(w * .1, h / 2)
            g.bezierCurveTo(w * .25, h * .68, w * .75, h * .68, w * .9, h / 2)
        } else if (kind === "cylinder") {
            g.ellipse(w * .15, h * .08, w * .7, h * .26)
            g.moveTo(w * .15, h * .21); g.lineTo(w * .15, h * .79)
            g.bezierCurveTo(w * .15, h * .97, w * .85, h * .97, w * .85, h * .79)
            g.lineTo(w * .85, h * .21)
        } else if (kind === "cone") {
            g.moveTo(w * .5, h * .08); g.lineTo(w * .12, h * .78)
            g.bezierCurveTo(w * .12, h * .98, w * .88, h * .98, w * .88, h * .78)
            g.closePath()
        } else if (kind === "torus") {
            g.ellipse(w * .06, h * .22, w * .88, h * .56)
            g.moveTo(w * .7, h * .5)
            g.ellipse(w * .32, h * .42, w * .36, h * .16)
        } else if (kind === "plane") {
            g.moveTo(w * .3, h * .3); g.lineTo(w * .95, h * .3); g.lineTo(w * .7, h * .7); g.lineTo(w * .05, h * .7)
            g.closePath()
        } else if (kind === "mesh") {
            // An imported mesh: a few triangles of a surface.
            g.moveTo(w * .1, h * .8); g.lineTo(w * .35, h * .2); g.lineTo(w * .65, h * .3)
            g.lineTo(w * .9, h * .75); g.closePath()
            g.moveTo(w * .35, h * .2); g.lineTo(w * .5, h * .78)
            g.lineTo(w * .65, h * .3)
        } else {
            g.rect(w * .2, h * .2, w * .6, h * .6)
        }
        g.fill()
        g.stroke()
    }
}
