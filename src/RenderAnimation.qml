import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Omablend

// Renders the scene's animation in the window, as an image sequence or an
// MP4: a dialog that says what will be rendered (the range, the speed and
// the size, from the scene), asks for the kind, shows the progress and lets
// the run be canceled; and, out of sight, what draws each frame. That is
// RenderScene, drawn behind whatever covers this item at the render's size
// and grabbed for each frame the AnimationRender asks for, as F12's
// RenderJob does for one image, so it costs nothing until a run starts.
//
// It takes everything as properties, so it runs without Main.qml: place it
// under the viewport, filling the same area, as RenderJob is.
Item {
    id: job

    // The Backend, and the AnimationRender that runs it.
    property var scene: null
    property var render: null
    // Whether the window can draw on the GPU, and whether F12's render is
    // out (a run is refused meanwhile).
    property bool canRender: true
    property bool blocked: false
    property bool rightToLeft: false
    // Whether this item draws the frames the render asks for; a test that
    // answers with pictures of its own turns it off.
    property bool drawsFrames: true

    // A run is under way: the window's keys should wait.
    readonly property bool busy: render ? render.running : false
    // The dialog has the keyboard, from the moment it starts to open.
    readonly property bool active: dialog.active
    // The kind the dialog will render: "video" or "sequence".
    property string kind: "video"

    clip: true

    function open() {
        dialog.open()
    }
    // Closes the dialog, unless a run is under way: that is canceled first.
    function close() {
        if (!busy)
            dialog.close()
    }
    function start() {
        if (!render || busy)
            return
        if (kind === "video")
            render.chooseVideo()
        else
            render.chooseSequence()
    }

    Binding {
        target: job.render
        when: job.render !== null
        property: "gpu"
        value: job.canRender
    }
    Binding {
        target: job.render
        when: job.render !== null
        property: "blocked"
        value: job.blocked
    }

    // ---- What draws the frames.

    // The frames are drawn in this window, so once it is closed none would
    // come: the run is canceled. An encode carries on to the end, as a
    // save does, the app staying up for it.
    Connections {
        target: job.Window.window
        function onVisibleChanged() {
            if (job.Window.window && !job.Window.window.visible && job.busy && !job.render.encoding)
                job.render.cancel()
        }
    }

    Loader {
        id: loader
        objectName: "renderAnimationScene"
        // Only while frames are being drawn; the encode needs no GPU.
        readonly property bool wanted: job.drawsFrames && job.busy && !job.render.encoding
        // What is drawn: the scene, or where it has motion blur a copy of it as
        // it was at the start, so that nobody else who looks at the scene, the
        // traced view or an agent, is shown moments between its frames.
        property var drawn: null
        onWantedChanged: {
            if (wanted) {
                drawn = job.scene.renderScene()
                active = true
            } else {
                lens.cancel()
                active = false
                job.scene.endRenderScene(drawn)
            }
        }
        active: false
        asynchronous: false
        // The scene's own pixels: one pixel of the view to one of the image.
        width: job.scene ? job.scene.renderWidth / Screen.devicePixelRatio : 0
        height: job.scene ? job.scene.renderHeight / Screen.devicePixelRatio : 0
        sourceComponent: RenderScene { objects: loader.drawn }
    }

    Connections {
        target: job.render
        enabled: job.drawsFrames
        function onFrameRequested(frame) {
            // The picture and the meshes of the frame before are JavaScript's to
            // let go of, which doesn't know how large they are.
            gc()
            if (loader.drawn !== job.scene)
                loader.drawn.currentFrame = frame
            const view = loader.item as RenderScene
            view?.lightRoom()
            frames.count = 0
            frames.wanted = frame
        }
    }

    // The backend shows the frame before asking for it; Qt Quick 3D takes a
    // few frames to load meshes and shadows on the first, and one to draw
    // the change on each after. Three cover both.
    FrameAnimation {
        id: frames
        property int wanted: -1
        property int count: 0
        running: wanted >= 0 && loader.status === Loader.Ready
        onTriggered: {
            if (++count < 3)
                return
            const frame = wanted
            wanted = -1
            // A grab is counted in the screen's pixels times its scale; the
            // AnimationRender fits whatever arrives to the render's size.
            const scale = Screen.devicePixelRatio
            const size = Qt.size(job.scene.renderWidth / scale, job.scene.renderHeight / scale)
            const view = loader.item as Item
            if (view && lens.start(view, loader.drawn, size, job.scene.renderHeight)) {
                lens.frame = frame
                return
            }
            if (!view || !view.grabToImage(result => job.render.submitFrame(frame, result.image), size))
                job.render.submitFrame(frame, undefined)
        }
    }
    // A camera with a blur: each frame drawn through its lens and averaged
    // (see lensrender.h), as F12's render is.
    LensRender {
        id: lens
        property int frame: -1
        onFinished: image => job.render.submitFrame(frame, image)
    }
    Connections {
        target: job.render
        function onFinished() {
            lens.cancel()
        }
    }

    // ---- The dialog.

    Popup {
        id: dialog
        objectName: "renderAnimationDialog"

        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        Overlay.modal: Rectangle {
            color: Qt.rgba(theme.background.r, theme.background.g, theme.background.b, 0.7)
        }
        focus: true
        padding: 24
        // One width whatever it shows, so it doesn't jump as a run starts.
        width: 468
        // A run is canceled, never dismissed by a click beside it.
        closePolicy: job.busy ? Popup.NoAutoClose : Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        property bool active: false
        onAboutToShow: active = true
        onAboutToHide: active = false

        // Escape cancels a run, then closes.
        Shortcut {
            sequence: "Escape"
            enabled: dialog.visible && job.busy
            onActivated: job.render.cancel()
        }

        contentItem: ColumnLayout {
            spacing: 14
            LayoutMirroring.enabled: job.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Render Animation")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                objectName: "renderAnimationSummary"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                color: Qt.rgba(theme.foreground.r, theme.foreground.g, theme.foreground.b, 0.6)
                text: job.scene ? qsTr("Frames %1 to %2 at %3 fps, %4 × %5")
                                      .arg(job.scene.firstFrame).arg(job.scene.lastFrame).arg(job.scene.fps)
                                      .arg(job.scene.renderWidth).arg(job.scene.renderHeight)
                                : ""
            }

            ColumnLayout {
                spacing: 0
                enabled: !job.busy
                RadioButton {
                    objectName: "renderAnimationVideo"
                    text: qsTr("Video (MP4)")
                    checked: job.kind === "video"
                    onClicked: job.kind = "video"
                }
                RadioButton {
                    objectName: "renderAnimationSequence"
                    text: qsTr("Image sequence (a PNG per frame)")
                    checked: job.kind === "sequence"
                    onClicked: job.kind = "sequence"
                }
            }

            ProgressBar {
                objectName: "renderAnimationProgress"
                Layout.fillWidth: true
                visible: job.busy
                from: 0
                to: 1
                value: job.render ? job.render.progress : 0
            }
            Label {
                objectName: "renderAnimationStatus"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideMiddle
                visible: text !== ""
                text: !job.render ? ""
                    : job.busy ? (job.render.encoding ? qsTr("Encoding the video…")
                                                      : qsTr("Rendering frame %1").arg(job.render.frame))
                    : job.render.lastOutput !== "" && job.render.error === "" ? qsTr("Saved %1").arg(job.render.lastOutput)
                    : ""
            }
            Label {
                objectName: "renderAnimationError"
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                visible: text !== ""
                text: job.render ? job.render.error : ""
                color: theme.colors.red
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                Button {
                    objectName: "renderAnimationCancel"
                    text: job.busy ? qsTr("Cancel") : qsTr("Close")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: job.busy ? job.render.cancel() : dialog.close()
                }
                Button {
                    objectName: "renderAnimationStart"
                    // The keyboard starts here, so Return renders.
                    focus: true
                    enabled: !job.busy
                    highlighted: true
                    Material.roundedScale: theme.radius
                    Keys.onReturnPressed: job.start()
                    Keys.onEnterPressed: job.start()
                    onClicked: job.start()
                    contentItem: Label {
                        text: qsTr("Render…")
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }
}
