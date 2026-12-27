import QtQuick

// What came of letting things fall, in the window's words: the fields of the
// simulate, drape and cloth operations' results (see sceneopsphysics.cpp),
// what there is to mend first and why one couldn't be done.
QtObject {
    // "Ball, Crate and 3 more".
    function some(names) {
        const first = names.slice(0, 3).join(", ")
        return names.length > 3 ? qsTr("%1 and %2 more").arg(first).arg(names.length - 3) : first
    }
    function rounded(number) { return Number(number.toFixed(1)).toLocaleString(Qt.locale(), "f", number % 1 === 0 ? 0 : 1) }

    // The first line, and then the lines with something to look at.
    function outcome(kind, result) {
        if (kind === "simulate")
            return fallen(result.simulated)
        return worn(kind, (kind === "drape" ? result.draped : result.cloth) || [])
    }
    function fallen(did) {
        if (!did)
            return { heading: "", notes: [] }
        const notes = []
        const names = (list, more) => some(list) + (more ? " +" + more : "")
        if (did.stillMoving)
            notes.push(qsTr("Still moving at the end: %1. More frames give them time.").arg(names(did.stillMoving.map(one => one.object), did.stillMovingMore)))
        if (did.fellOff)
            notes.push(qsTr("Nothing was under them, so they fell away: %1.").arg(names(did.fellOff, did.fellOffMore)))
        if (did.overlapped)
            notes.push(qsTr("In each other from the start, and pushed apart: %1.").arg(names(did.overlapped.map(one => one.object + " – " + one.with), did.overlappedMore)))
        if (did.neverMoved)
            notes.push(qsTr("Never moved: %1.").arg(names(did.neverMoved, did.neverMovedMore)))
        if (did.hollowsFilled)
            notes.push(qsTr("Hit things as if they were filled: %1. What lies still has its true shape.").arg(names(did.hollowsFilled, did.hollowsFilledMore)))
        return {
            heading: did.allRestFrom !== undefined ? qsTr("All at rest from frame %1").arg(did.allRestFrom) : qsTr("At rest at the end: %1").arg(did.atRest),
            notes: notes
        }
    }
    function worn(kind, cloths) {
        const notes = []
        // Of two that go through each other, once.
        const told = {}
        for (const one of cloths) {
            if (one.atRest === false && !one.fellAway)
                notes.push(qsTr("%1 still moved after %2 seconds, and is as it was then. Do it again to go on.").arg(one.object).arg(rounded(one.seconds)))
            if (one.fellAway)
                notes.push(kind === "drape" ? qsTr("Nothing stopped %1. Put it over something.").arg(one.object)
                                            : qsTr("Nothing stopped %1. Put it over something, or pin it.").arg(one.object))
            if (one.stretched !== undefined)
                notes.push(qsTr("%1 is stretched by up to %2 %.").arg(one.object).arg(Math.round(100 * one.stretched)))
            if (one.throughOthers !== undefined)
                notes.push(kind === "drape" ? qsTr("%1 goes through what it lies on. Begin with it clear of everything, or make it finer.").arg(one.object)
                                            : qsTr("%1 goes through what it hits, worst at frame %2. Begin with it clear of everything, or make it finer.").arg(one.object).arg(one.throughOthers.frame))
            if (one.throughItself !== undefined)
                notes.push(kind === "drape" ? qsTr("%1 goes through itself in places.").arg(one.object)
                                            : qsTr("%1 goes through itself, worst at frame %2.").arg(one.object).arg(one.throughItself.frame))
            for (const other of one.throughCloth || []) {
                const pair = [one.object, other.object].sort().join("\n")
                if (!told[pair])
                    notes.push(qsTr("%1 and %2 go through each other. Begin with them apart.").arg(one.object).arg(other.object))
                told[pair] = true
            }
        }
        const names = some(cloths.map(one => one.object))
        return { heading: kind === "drape" ? qsTr("%1 has settled").arg(names) : qsTr("%1 moves as cloth").arg(names), notes: notes }
    }

    // Why it couldn't be done. English stays only under a kind nobody named.
    function trouble(why) {
        const name = (why.names || [])[0] || "", other = (why.names || [])[1] || ""
        switch (why.kind) {
        case "changed": return qsTr("%1 was changed meanwhile, so the result was dropped.").arg(some(why.names))
        case "memory": return qsTr("There wasn't enough memory for it. The scene is as it was.")
        case "driven": return qsTr("%1 is moved by a formula, a path or an aim, so it can't fall.").arg(name)
        case "carried": return qsTr("%1 is carried by %2, which moves by itself. Let %2 fall instead, or take %1 out from under it.").arg(name).arg(other)
        case "skin": return qsTr("%1 is bent by bones, so it can't fall as one solid thing.").arg(name)
        case "nothing": return qsTr("%1 has no mesh to fall with.").arg(name)
        case "faces": return qsTr("%1 changes its faces as it moves, as a live cut does. Apply its modifiers first, or leave it out of what is landed on.").arg(name)
        case "modifiers": return qsTr("%1 has modifiers that would change its shape again. Apply them first.").arg(name)
        case "flat": return qsTr("%1 is scaled to nothing.").arg(name)
        case "shapes": return qsTr("%1 has shapes of its own. Remove them first.").arg(name)
        case "points": return qsTr("%1 has too many points to be cloth.").arg(name)
        case "crowded": return qsTr("%1 lies on itself or another cloth in too many places. Make it coarser, or take fewer cloths.").arg(name)
        case "lost": return qsTr("%1 was thrown about too fast to follow. Begin with it clear of everything.").arg(name)
        case "much": return qsTr("These cloths together are too much at once. Make them coarser, or take fewer.")
        case "long": return qsTr("This cloth is too much for so many frames. Make it coarser, or take fewer frames.")
        case "many": return qsTr("These are too many to fall at once.")
        case "frames": return qsTr("These are too many frames at once.")
        }
        return qsTr("It couldn't be done:") + " " + (why.text || "")
    }
}
