import QtQuick
import Omablend

// F12's render in the window: RenderScene drawn behind the viewport at the
// render's size, out of sight, grabbed once it has drawn, and handed to the
// backend to ask where to save it. It is only loaded for the render, so it
// costs nothing at launch or between renders, and the window keeps
// drawing and answering while it waits on the frames.
Item {
    id: job

    // Out from F12 until the render is saved, dropped or has failed.
    readonly property bool busy: loader.active

    // What is drawn: the backend, or a copy of it that can go through the
    // moments of motion blur without the window showing them.
    property var scene: backend

    clip: true

    // Whether it started: the backend says why not in `error` (no camera,
    // no GPU, a render still being saved).
    function start(gpu) {
        if (busy || !backend.startRender(gpu))
            return false
        scene = backend.renderScene()
        loader.active = true
        return true
    }
    // The backend has answered for the render: saved, dropped or failed.
    function done() {
        lens.cancel()
        loader.active = false
        frames.count = 0
        // Left as what the view was given, which goes before it does: any other
        // scene would be taken in once more by a view on its way out.
        backend.endRenderScene(scene)
    }

    // A camera with a blur is drawn through its lens, a frame for each point on
    // it, and what moves while the shutter is open a frame for each moment, and
    // what they come to handed over instead (see lensrender.h).
    LensRender {
        id: lens
        onFinished: image => backend.chooseSaveRender(image)
    }

    Loader {
        id: loader
        active: false
        asynchronous: false
        // The scene's own pixels: one pixel of the view to one of the image.
        width: backend.renderWidth / Screen.devicePixelRatio
        height: backend.renderHeight / Screen.devicePixelRatio
        sourceComponent: RenderScene { objects: job.scene }
        onLoaded: frames.count = 0
    }

    // Qt Quick 3D loads meshes and shadow maps on its first frames; the
    // grab waits out a few before it asks.
    FrameAnimation {
        id: frames
        property int count: 0
        running: loader.status === Loader.Ready
        onTriggered: {
            if (++count !== 3)
                return
            // A grab's size is counted in the screen's own pixels times its
            // scale, so on a display scaled 1.6 the plain size comes back
            // 1.6 times too large. The backend still fits whatever arrives.
            const scale = Screen.devicePixelRatio
            const size = Qt.size(backend.renderWidth / scale, backend.renderHeight / scale)
            const view = loader.item as Item
            if (view && lens.start(view, job.scene, size, backend.renderHeight))
                return
            if (!view || !view.grabToImage(result => backend.chooseSaveRender(result.image), size))
                backend.chooseSaveRender(undefined)
        }
    }
}
