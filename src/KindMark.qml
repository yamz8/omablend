import QtQuick

// A small outline of a primitive, a light, a camera or a bone, so the list and the
// add menu tell a cube from a cylinder, or a sun from a spot, at a glance
// without words.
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
        } else if (kind === "curve") {
            // A bend each way, with a point at either end.
            g.fillStyle = color
            g.arc(w * .14, h * .8, w * .1, 0, Math.PI * 2)
            g.moveTo(w * .96, h * .2)
            g.arc(w * .86, h * .2, w * .1, 0, Math.PI * 2)
            g.fill()
            g.stroke()
            g.beginPath()
            g.fillStyle = "transparent"
            g.moveTo(w * .14, h * .8)
            g.bezierCurveTo(w * .3, h * -.1, w * .7, h * 1.1, w * .86, h * .2)
        } else if (kind === "text") {
            // A letter T with a foot.
            g.moveTo(w * .14, h * .3); g.lineTo(w * .14, h * .14); g.lineTo(w * .86, h * .14); g.lineTo(w * .86, h * .3)
            g.moveTo(w * .5, h * .14); g.lineTo(w * .5, h * .88)
            g.moveTo(w * .34, h * .88); g.lineTo(w * .66, h * .88)
        } else if (kind === "collection") {
            // A folder with its tab.
            g.moveTo(w * .08, h * .82); g.lineTo(w * .08, h * .2); g.lineTo(w * .4, h * .2); g.lineTo(w * .5, h * .34)
            g.lineTo(w * .92, h * .34); g.lineTo(w * .92, h * .82)
            g.closePath()
        } else if (kind === "mesh") {
            // An imported mesh: a few triangles of a surface.
            g.moveTo(w * .1, h * .8); g.lineTo(w * .35, h * .2); g.lineTo(w * .65, h * .3)
            g.lineTo(w * .9, h * .75); g.closePath()
            g.moveTo(w * .35, h * .2); g.lineTo(w * .5, h * .78)
            g.lineTo(w * .65, h * .3)
        } else if (kind === "sun") {
            // A disc and its rays.
            g.arc(w / 2, h / 2, w * .2, 0, Math.PI * 2)
            g.fill()
            for (let i = 0; i < 8; ++i) {
                const a = i * Math.PI / 4
                g.moveTo(w / 2 + Math.cos(a) * w * .32, h / 2 + Math.sin(a) * h * .32)
                g.lineTo(w / 2 + Math.cos(a) * w * .46, h / 2 + Math.sin(a) * h * .46)
            }
        } else if (kind === "point") {
            // A bulb hanging from its cord.
            g.moveTo(w * .5, h * .04); g.lineTo(w * .5, h * .3)
            g.moveTo(w * .78, h * .6)
            g.arc(w / 2, h * .6, w * .28, 0, Math.PI * 2)
            g.fill()
            g.moveTo(w * .5, h * .78); g.lineTo(w * .5, h * .96)
        } else if (kind === "spot") {
            // A lamp and the cone it throws.
            g.moveTo(w * .35, h * .08); g.lineTo(w * .65, h * .08); g.lineTo(w * .58, h * .3); g.lineTo(w * .42, h * .3)
            g.closePath()
            g.fill()
            g.moveTo(w * .42, h * .3); g.lineTo(w * .1, h * .92); g.lineTo(w * .9, h * .92); g.lineTo(w * .58, h * .3)
        } else if (kind === "area") {
            // A panel seen a little from the side, and the light it throws.
            g.moveTo(w * .14, h * .1); g.lineTo(w * .4, h * .22); g.lineTo(w * .4, h * .9); g.lineTo(w * .14, h * .78)
            g.closePath()
            g.fill()
            for (const y of [.34, .56, .78]) {
                g.moveTo(w * .54, h * y); g.lineTo(w * .92, h * y)
            }
        } else if (kind === "camera") {
            // A body, its lens, and the viewfinder on top.
            g.rect(w * .08, h * .32, w * .84, h * .56)
            g.fill()
            g.moveTo(w * .66, h * .6)
            g.arc(w / 2, h * .6, w * .16, 0, Math.PI * 2)
            g.moveTo(w * .3, h * .32); g.lineTo(w * .38, h * .16); g.lineTo(w * .62, h * .16); g.lineTo(w * .7, h * .32)
        } else if (kind === "bone") {
            // Slim and long, thickest near its head.
            g.moveTo(w * .2, h * .9); g.lineTo(w * .22, h * .56); g.lineTo(w * .86, h * .1); g.lineTo(w * .5, h * .82)
            g.closePath()
            g.moveTo(w * .22, h * .56); g.lineTo(w * .5, h * .82)
        } else {
            g.rect(w * .2, h * .2, w * .6, h * .6)
        }
        g.fill()
        g.stroke()
    }
}
