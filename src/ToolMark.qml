import QtQuick
import QtQuick.Shapes

// The toolbar's icons, in lines on a square of 16: what each shows is said in
// its tooltip. Shapes rather than a Canvas, which paints itself a moment late.
Item {
    id: mark

    property string glyph
    property color color: theme.foreground

    implicitWidth: 16
    implicitHeight: 16

    readonly property string circle: "M8 2.25 A5.75 5.75 0 1 1 8 13.75 A5.75 5.75 0 1 1 8 2.25 Z"
    readonly property var lines: ({
        "menu": "M2.5 4 H13.5 M2.5 8 H13.5 M2.5 12 H13.5",
        "add": "M8 2.5 V13.5 M2.5 8 H13.5",
        "grab": "M8 1.5 V14.5 M1.5 8 H14.5 M6 3.5 L8 1.5 L10 3.5 M6 12.5 L8 14.5 L10 12.5 M3.5 6 L1.5 8 L3.5 10 M12.5 6 L14.5 8 L12.5 10",
        "rotate": "M13.6 7.2 A5.75 5.75 0 1 1 10.9 3.05 M8.2 1.6 L11.2 3.1 L9.8 6.1",
        "scale": "M2 8.5 H7.5 V14 H2 Z M9.5 6.5 L14 2 M10 2 H14 V6",
        "edit": "M3.5 3.5 H12.5 V12.5 H3.5 Z",
        "sculpt": "M13.8 2.2 L8.2 8.4 M9.6 9.8 L6.8 7 C4.6 7.2 4.4 9 4 10.6 C3.7 11.9 3 12.8 2 13.4 C5.5 14.6 9 13.4 9.6 9.8 Z",
        "draw": "M1.5 12 H4 C5.5 12 5.5 6 8 6 C10.5 6 10.5 12 12 12 H14.5 M8 1.5 V3.8",
        "inflate": "M8 5 A3 3 0 1 1 8 11 A3 3 0 1 1 8 5 Z M8 2.8 V1 M8 13.2 V15 M2.8 8 H1 M13.2 8 H15",
        "crease": "M1.5 12.5 C5 12.5 7 10 8 3 C9 10 11 12.5 14.5 12.5",
        "smooth": "M1.5 6 C4 2.5 6 2.5 8 6 C10 9.5 12 9.5 14.5 6 M1.5 12.5 H14.5",
        "flatten": "M1.5 12.5 C3 12.5 3.5 8.5 5 8.5 H11 C12.5 8.5 13 12.5 14.5 12.5 M3.5 5 H12.5",
        "pinch": "M1.5 8 H6 M4 5.8 L6.2 8 L4 10.2 M14.5 8 H10 M12 5.8 L9.8 8 L12 10.2 M8 3 V13",
        "rough": "M1.5 10 L3.5 6 L5 9 L7 3.5 L9 10 L10.5 6.5 L12.5 11 L14.5 7",
        "mask": circle,
        "wireframe": circle + " M2.25 8 C4 10.3 12 10.3 13.75 8 M8 2.25 C5.2 4.5 5.2 11.5 8 13.75",
        "solid": circle,
        "material": circle,
        "traced": "M8 5 A3 3 0 1 1 8 11 A3 3 0 1 1 8 5 Z M8 1 V2.6 M8 13.4 V15 M1 8 H2.6 M13.4 8 H15 M3.05 3.05 L4.2 4.2 M11.8 11.8 L12.95 12.95 M3.05 12.95 L4.2 11.8 M11.8 4.2 L12.95 3.05"
    })
    readonly property var fills: ({
        "edit": "M1.75 1.75 H5.25 V5.25 H1.75 Z M10.75 1.75 H14.25 V5.25 H10.75 Z M1.75 10.75 H5.25 V14.25 H1.75 Z M10.75 10.75 H14.25 V14.25 H10.75 Z",
        "solid": circle,
        "mask": "M2.25 8 A5.75 5.75 0 0 0 13.75 8 Z",
        "material": "M8 2.25 A5.75 5.75 0 0 1 8 13.75 Z"
    })

    Shape {
        width: 16
        height: 16
        anchors.centerIn: parent
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: mark.color
            strokeWidth: 1.4
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: mark.lines[mark.glyph] || "" }
        }
        ShapePath {
            strokeColor: "transparent"
            strokeWidth: -1
            fillColor: mark.color
            PathSvg { path: mark.fills[mark.glyph] || "" }
        }
    }
}
