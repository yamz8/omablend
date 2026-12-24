#include <QJsonObject>

#include "backend.h"
#include "meshes.h"
#include "text.h"

// Backend's texts: words made solid (see text.h), and what the window changes
// of them.

bool Backend::setText(int id, const Text &text) { return setMadeMesh(id, textMesh(text)); }

QVariantMap Backend::text() const {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].mesh.text)
        return {};
    const Text &text = *m_objects[row].mesh.text;
    return {{"string", text.string},
            {"font", text.font},
            {"fontMissing", !hasFont(text)},
            {"bold", text.bold},
            {"italic", text.italic},
            {"size", text.size},
            {"depth", text.depth},
            {"align", text.align == Text::Left ? "left" : text.align == Text::Right ? "right" : "center"},
            {"width", text.width},
            {"lineSpacing", text.lineSpacing},
            {"letterSpacing", text.letterSpacing},
            {"steps", text.steps}};
}

bool Backend::setTextValue(int id, const QString &field, const QVariant &value) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].mesh.text)
        return false;
    QJsonObject json = textToJson(*m_objects[row].mesh.text);
    json.insert(field, QJsonValue::fromVariant(value));
    Text text;
    QString why;
    return textFromJson(json, &text, &why) && setText(id, text);
}

void Backend::previewText(int id, const QString &words) {
    const int row = rowOf(id);
    if (row < 0 || !std::as_const(m_objects)[row].mesh.text || words.size() > Text::maxLength)
        return;
    Text text = *std::as_const(m_objects)[row].mesh.text;
    text.string = words;
    const PolyMesh mesh = words.trimmed().isEmpty() ? PolyMesh() : textMesh(text);
    if (mesh.isEmpty() || std::as_const(m_objects)[row].mesh == mesh)
        return;
    beginDrag({id});
    m_objects[row].mesh = mesh;
    changed(row);
    updateDirty();
}

bool Backend::textToMesh(int id) {
    const int row = rowOf(id);
    return row >= 0 && std::as_const(m_objects)[row].mesh.text && forgetSource(row);
}
