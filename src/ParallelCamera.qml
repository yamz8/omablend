import QtQuick
import QtQuick3D as Q3D

// The eye of a camera without perspective: what is in front of the plane it
// stands in, all seen one way, so many scene units from top to bottom.
//
// Qt Quick 3D reckons how a surface is seen, for its sheen and its reflections,
// from where the camera is even when it has no perspective, and how deep its
// creases are as if it had some. So the eye is put at least 200 times that
// height farther back, where all lines of sight are as good as one way, and
// farther than it sees ahead for a render, where depth is as good as even; and what is
// between there and the camera isn't drawn. Nothing else tells the difference.
//
// With a lens it is the eye at one point of it, as in RenderScene.qml: moved
// aside, and all seen slightly aslant, so that what lies in focus stays where it
// is. No setting of Qt Quick 3D's says that, but an outer node that turns and
// stretches and an inner one that turns do, together.
Q3D.Node {
    id: standing

    // How many scene units it shows, and in how many pixels.
    property real height: 1
    property real pixels: 1
    // How far ahead it sees at least, in scene units: it may stand as far off as
    // it likes, and sees all there is.
    property real reach: 500
    // The Backend's shadowFit: the scale the scene is drawn at, and where it is.
    property var fit: ({scale: 1})
    // The layers it sees.
    property int sees: Q3D.ContentLayer.LayerAll
    readonly property real unit: fit.scale
    readonly property real farthest: {
        if (fit.middle === undefined)
            return 0
        const ahead = rotation.times(Qt.vector3d(0, 0, -1))
        return fit.middle.minus(position).dotProduct(ahead) + fit.radius
    }
    // How much farther from what the lights shade the eye is than a camera with
    // perspective that sees it well, in Qt Quick 3D's units: shadows are drawn
    // no farther off than a set length.
    readonly property real eyeBack: (back + Math.max(0, farthest)) * unit
    // To the middle of what is shown, across and up, in scene units.
    property vector2d middle: Qt.vector2d(0, 0)
    property vector2d shift: Qt.vector2d(0, 0)
    property real focus: 5
    readonly property alias eye: eye

    readonly property real far: Math.max(reach, 1.01 * farthest)
    // Whether creases are darkened. Where they aren't it is exactly 200 heights,
    // which editfaces.vert goes by.
    property bool creases: false
    // Any farther than a thousand heights and the numbers would be too coarse for
    // the smallest it shows.
    readonly property real back: !creases ? 200 * height : Math.max(200 * height, Math.min(4 * far, 1000 * height))
    readonly property vector2d slant: Qt.vector2d(shift.x / Math.max(0.001, focus), shift.y / Math.max(0.001, focus))
    // The slant as a turn, a stretch and a turn: with s how much it leans, the
    // parts of [1 s; 0 1], in the plane it leans in.
    readonly property real lean: Math.sqrt(slant.x * slant.x + slant.y * slant.y)
    readonly property real aside: lean > 0 ? Math.atan2(slant.y, slant.x) * 180 / Math.PI : 0
    readonly property real stretch: (Math.sqrt(4 + lean * lean) + lean) / 2
    readonly property real inward: lean > 0 ? Math.atan2(2 * lean, -lean * lean) / 2 : 0
    readonly property real outward: lean > 0 ? Math.atan2(Math.sin(inward), Math.cos(inward) + lean * Math.sin(inward)) : 0
    readonly property real longer: unit * Math.sqrt(1 + lean * lean)

    function turned(about, degrees) { return Q3D.Quaternion.fromAxisAndAngle(about, degrees) }

    Q3D.Node {
        position: Qt.vector3d(standing.middle.x + standing.shift.x + standing.slant.x * standing.back,
                              standing.middle.y + standing.shift.y + standing.slant.y * standing.back, standing.back)
        rotation: standing.turned(Qt.vector3d(0, 0, 1), standing.aside).times(standing.turned(Qt.vector3d(0, 1, 0), -standing.outward * 180 / Math.PI))
        scale: Qt.vector3d(standing.stretch, 1, 1 / standing.stretch)
        Q3D.OrthographicCamera {
            id: eye
            layers: standing.sees
            rotation: standing.turned(Qt.vector3d(0, 1, 0), standing.inward * 180 / Math.PI).times(standing.turned(Qt.vector3d(0, 0, 1), -standing.aside))
            horizontalMagnification: standing.pixels / standing.height / standing.unit
            verticalMagnification: horizontalMagnification
            clipNear: (standing.back + Math.min(0.05, 0.05 * standing.height)) * standing.longer
            clipFar: (standing.back + standing.far) * standing.longer
        }
    }
}
