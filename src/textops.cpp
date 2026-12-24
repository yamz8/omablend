#include "textops.h"

#include "meshes.h"
#include "text.h"

namespace {
QJsonObject withFields(QJsonObject text, const QJsonObject &op) {
    for (const QString &field : textFields())
        if (op.contains(field))
            text.insert(field, op.value(field));
    return text;
}
} // namespace

const QStringList &textFields() {
    static const QStringList fields{"string", "font", "bold", "italic", "size", "depth", "align", "width", "lineSpacing",
                                    "letterSpacing", "steps"};
    return fields;
}

std::optional<PolyMesh> textFrom(const QJsonObject &op, QString *error) {
    Text text;
    if (!textFromJson(withFields({}, op), &text, error))
        return std::nullopt;
    const PolyMesh mesh = textMesh(text, error);
    return mesh.isEmpty() ? std::nullopt : std::optional(mesh);
}

bool changeText(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const auto fail = [&](const QString &why) {
        *error = '"' + object.name + "\": " + why;
        return false;
    };
    if (!object.mesh.text)
        return fail("it isn't text, or was changed into a plain mesh; make one with the text operation");
    Text text;
    QString why;
    if (!textFromJson(withFields(textToJson(*object.mesh.text), op), &text, &why))
        return fail(why);
    // Said here, as the scene only knows that it can't be done.
    if (textMesh(text, &why).isEmpty())
        return fail(why);
    return backend.setText(object.id, text) || fail("that makes no shape");
}
