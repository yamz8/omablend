import QtQuick

// What became of an object, in words and in a colour, wherever a change is
// shown: ChangeCard.qml and VariantsView.qml.
QtObject {
    // The same in the pictures of a change; see changepicture.cpp.
    function colorOf(how) { return how === "added" ? "#9ece6a" : how === "removed" ? "#f7768e" : "#e0af68" }
    function deed(name) {
        switch (name) {
        case "moved": return qsTr("moved")
        case "turned": return qsTr("turned")
        case "scaled": return qsTr("scaled")
        case "reshaped": return qsTr("reshaped")
        case "renamed": return qsTr("renamed")
        case "recoloured": return qsTr("recoloured")
        case "changed the material of": case "changed the texture of": return qsTr("material")
        case "showed": return qsTr("shown")
        case "hid": return qsTr("hidden")
        case "changed the light of": return qsTr("light")
        case "changed the lens of": return qsTr("lens")
        case "relinked": return qsTr("new parent")
        case "regrouped": return qsTr("new collection")
        case "changed the modifiers of": return qsTr("modifiers")
        case "changed the animation of": return qsTr("animation")
        }
        return qsTr("changed")
    }
    function deeds(item) {
        if (item.how === "added")
            return qsTr("added")
        if (item.how === "removed")
            return qsTr("removed")
        return item.deeds.map(deed).filter((d, i, all) => all.indexOf(d) === i).join(", ")
    }
}
