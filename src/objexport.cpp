#include "objexport.h"

#include <QBuffer>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QSaveFile>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <numeric>
#include <vector>

#include "smoothing.h"

#include "attributes.h"
#include "materialparts.h"
#include "meshes.h"
#include "sceneimage.h"
#include "textureexport.h"

namespace {
// QString::number never uses the locale, so a Danish desktop still writes
// 0.5 and not 0,5.
QString number(float value) {
    return QString::number(value, 'f', 6);
}

// OBJ and MTL names end at whitespace, and an importer joins equal ones, so
// each object's name is made one word and kept apart from the others. A
// backslash at the end would join the next line to it, and a # at the start
// make a comment of it.
QString uniqueName(const QString &name, QSet<QString> *taken) {
    QString base = name.simplified().replace(' ', '_').replace('\\', '_');
    if (base.startsWith('#'))
        base[0] = '_';
    if (base.isEmpty())
        base = "object";
    QString candidate = base;
    for (int n = 2; taken->contains(candidate); ++n)
        candidate = QString("%1_%2").arg(base).arg(n);
    taken->insert(candidate);
    return candidate;
}
} // namespace

QString mtlPathFor(const QString &objPath) {
    const QFileInfo info(objPath);
    if (info.suffix().compare("obj", Qt::CaseInsensitive) == 0)
        return objPath.left(objPath.size() - 3) + "mtl";
    return objPath + ".mtl";
}

ObjCounts countObj(const QVector<SceneObject> &objects) {
    ObjCounts counts;
    for (const SceneObject &object : objects) {
        const PolyMesh mesh = evaluatedMesh(object);
        counts.vertices += int(mesh.vertices.size());
        counts.faces += int(mesh.faces.size());
        for (const Face face : mesh.faces)
            counts.triangles += int(face.size()) - 2;
    }
    return counts;
}

namespace {
QString smoothLine(const QVector<int> &groups) {
    if (groups.isEmpty())
        return "s off\n";
    QString line = "s";
    for (int group : groups)
        line += ' ' + QString::number(group);
    return line + '\n';
}

// Groups that say the same split the drawn normals do. Empty shares with none
// (`s off`): every internal edge is sharp. One number, where none is. A face
// is in more than one only where a sharp edge sits inside a run of faces that
// are smooth together, which one number can't say: a cube with a single sharp
// edge. Two faces then share an edge where their lists overlap.
QVector<QVector<int>> smoothingGroups(const PolyMesh &mesh, Shading shading) {
    const int faceCount = int(mesh.faces.size());
    QVector<QVector<int>> groups(faceCount);
    if (faceCount == 0)
        return groups;
    const QVector<MeshEdge> edges = meshEdges(mesh);
    const int edgeCount = int(edges.size());
    if (edgeCount == 0) {
        for (QVector<int> &set : groups)
            set = QVector<int>{1};
        return groups;
    }
    const auto atEdge = [&](int a, int b) { return edgeNumber(edges, makeEdge(a, b)); };
    std::vector<int> first(size_t(edgeCount) + 1, 0);
    for (int f = 0; f < faceCount; ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype c = 0; c < face.size(); ++c)
            if (const qsizetype at = atEdge(face[c], face[(c + 1) % face.size()]); at >= 0)
                ++first[size_t(at) + 1];
    }
    for (int e = 0; e < edgeCount; ++e)
        first[size_t(e) + 1] += first[size_t(e)];
    std::vector<int> listed(size_t(first.back()));
    {
        std::vector<int> next(first.begin(), first.end() - 1);
        for (int f = 0; f < faceCount; ++f) {
            const Face face = mesh.faces[f];
            for (qsizetype c = 0; c < face.size(); ++c)
                if (const qsizetype at = atEdge(face[c], face[(c + 1) % face.size()]); at >= 0)
                    listed[size_t(next[size_t(at)]++)] = f;
        }
    }
    // The distinct faces on each edge. One that walks an edge twice is still one.
    std::vector<int> span(size_t(edgeCount) + 1), on;
    on.reserve(listed.size());
    for (int e = 0; e < edgeCount; ++e) {
        span[size_t(e)] = int(on.size());
        int *begin = listed.data() + first[size_t(e)], *end = listed.data() + first[size_t(e) + 1];
        std::sort(begin, end);
        for (int *p = begin; p != end; ++p)
            if (p == begin || *p != p[-1])
                on.push_back(*p);
    }
    span[size_t(edgeCount)] = int(on.size());

    const QVector<float> *marks = sharpMarks(mesh);
    if (!marks || marks->size() != edges.size() || shading == Shading::Flat)
        marks = nullptr;
    const bool byAngle = shading != Shading::Flat && shading != Shading::Smooth;
    const float limit = std::cos(qDegreesToRadians(shading == Shading::Rounded ? roundedAngle : smoothAngle));
    QVector<QVector3D> ways;
    if (byAngle) {
        ways.resize(faceCount);
        for (int f = 0; f < faceCount; ++f)
            ways[f] = faceNormal(mesh, f);
    }
    std::vector<char> sharp(size_t(edgeCount), 0);
    bool anySharp = false, anySmooth = false;
    for (int e = 0; e < edgeCount; ++e) {
        const int count = span[size_t(e) + 1] - span[size_t(e)];
        if (count < 2)
            continue;
        bool isSharp = shading == Shading::Flat || (marks && marks->at(e) != 0);
        if (!isSharp && byAngle) {
            const int *faces = on.data() + span[size_t(e)];
            for (int i = 0; i < count && !isSharp; ++i) {
                const QVector3D &a = ways[faces[i]];
                if (a.isNull())
                    continue;
                for (int j = i + 1; j < count; ++j) {
                    const QVector3D &b = ways[faces[j]];
                    if (!b.isNull() && QVector3D::dotProduct(a, b) < limit) {
                        isSharp = true;
                        break;
                    }
                }
            }
        }
        sharp[size_t(e)] = char(isSharp);
        anySharp = anySharp || isSharp;
        anySmooth = anySmooth || !isSharp;
    }
    // None sharp, including a face that meets no other: one group. Every
    // internal edge sharp is off.
    if (!anySharp) {
        for (QVector<int> &set : groups)
            set = QVector<int>{1};
        return groups;
    }
    if (!anySmooth)
        return groups;

    std::vector<int> parent(static_cast<size_t>(faceCount));
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&](int f) {
        int root = f;
        while (parent[size_t(root)] != root)
            root = parent[size_t(root)];
        while (f != root) {
            const int up = parent[size_t(f)];
            parent[size_t(f)] = root;
            f = up;
        }
        return root;
    };
    for (int e = 0; e < edgeCount; ++e) {
        if (sharp[size_t(e)] || span[size_t(e) + 1] - span[size_t(e)] < 2)
            continue;
        const int *faces = on.data() + span[size_t(e)];
        const int root = find(faces[0]);
        for (int i = 1; i < span[size_t(e) + 1] - span[size_t(e)]; ++i)
            if (const int other = find(faces[i]); other != root)
                parent[size_t(other)] = root;
    }
    // A sharp edge whose two faces can still be reached across smooth ones
    // sits inside the run. One number for the run would smooth that edge too.
    std::vector<char> hard(size_t(faceCount), 0);
    for (int e = 0; e < edgeCount; ++e) {
        if (!sharp[size_t(e)] || span[size_t(e) + 1] - span[size_t(e)] < 2)
            continue;
        const int *faces = on.data() + span[size_t(e)];
        const int root = find(faces[0]);
        for (int i = 1; i < span[size_t(e) + 1] - span[size_t(e)]; ++i)
            if (find(faces[i]) == root)
                hard[size_t(root)] = 1;
    }
    int next = 1;
    std::vector<int> simple(size_t(faceCount), 0);
    for (int f = 0; f < faceCount; ++f) {
        const int root = find(f);
        if (hard[size_t(root)])
            continue;
        if (simple[size_t(root)] == 0)
            simple[size_t(root)] = next++;
        groups[f] = QVector<int>{simple[size_t(root)]};
    }
    for (int e = 0; e < edgeCount; ++e) {
        if (sharp[size_t(e)] || span[size_t(e) + 1] - span[size_t(e)] < 2)
            continue;
        const int *faces = on.data() + span[size_t(e)];
        if (!hard[size_t(find(faces[0]))])
            continue;
        const int id = next++;
        for (int i = 0; i < span[size_t(e) + 1] - span[size_t(e)]; ++i)
            groups[faces[i]] << id;
    }
    for (QVector<int> &set : groups) {
        std::sort(set.begin(), set.end());
        set.erase(std::unique(set.begin(), set.end()), set.end());
    }
    return groups;
}
} // namespace

bool writeObj(const QVector<SceneObject> &objects, const QString &objPath, QString *detail) {
    const QString mtlPath = mtlPathFor(objPath);
    QString obj = "# Omablend\nmtllib " + QFileInfo(mtlPath).fileName() + "\n";
    QString mtl = "# Omablend\n";
    QSet<QString> names;
    // OBJ indices count from 1 across the whole file.
    int base = 1;
    int normalBase = 1;
    int texcoordBase = 1;
    // The images, put beside the .mtl, each once.
    const QString folder = QFileInfo(mtlPath).absolutePath();
    QSet<QString> placedNames;
    QHash<QString, QString> placed;
    auto place = [&](const QString &path) -> QString {
        if (path.isEmpty() || (!sceneimage::isBuiltin(path) && sceneimage::probe(path) != sceneimage::Status::Ok))
            return {};
        auto found = placed.constFind(path);
        if (found != placed.constEnd())
            return *found;
        QString why;
        const QString name = placeImage(path, folder, &placedNames, &why);
        placed.insert(path, name);
        return name;
    };
    // A grey picture of what is clear, which some programs read by its grey and
    // others, as Blender, by its alpha: so it has both.
    auto placeClear = [&](const QString &path) -> QString {
        const QString key = "clear " + path;
        if (const auto found = placed.constFind(key); found != placed.constEnd())
            return *found;
        const QImage grey = sceneimage::load(path);
        const QImage both = sceneimage::withAlpha(grey, grey, 0);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        QString why;
        const QString name = !both.isNull() && both.save(&buffer, "PNG")
            ? placeBytes(QFileInfo(path).completeBaseName().simplified().replace(' ', '_') + "-clear.png", bytes, folder, &placedNames, &why)
            : QString();
        placed.insert(key, name);
        return name;
    };
    // Writes a material, and returns whether it has images that need
    // coordinates to lie by.
    auto writeMaterial = [&](const WornMaterial &one, const QString &name) {
        const QColor color = one.color.toRgb();
        mtl += QString("\nnewmtl %1\nKa 0 0 0\nKd %2 %3 %4\nKs 0 0 0\nd %5\nillum 1\n")
                   .arg(name, number(color.redF()), number(color.greenF()), number(color.blueF()),
                        number(color.alphaF()));
        // The material as far as MTL goes: roughness and metallic in the
        // PBR extension's Pr and Pm, which Blender and others read, and a
        // glow as Ke, the colour it gives off.
        const SurfaceMaterial &surface = one.material;
        mtl += QString("Pr %1\nPm %2\n").arg(number(surface.roughness), number(surface.metallic));
        // Glass, coat and sheen as Blender has them, where a full coat is 4.
        // They are only there for a surface that has them.
        if (surface.ior != SurfaceMaterial::defaultIor)
            mtl += QString("Ni %1\n").arg(number(surface.ior));
        if (surface.transmission > 0)
            mtl += QString("Tf %1 %1 %1\n").arg(number(surface.transmission));
        if (surface.layers.clearcoat > 0)
            mtl += QString("Pc %1\nPcr %2\n").arg(number(4 * surface.layers.clearcoat), number(surface.layers.clearcoatRoughness));
        if (surface.layers.sheen > 0)
            mtl += QString("Ps %1\n").arg(number(surface.layers.sheen));
        // A picture of what glows has its own colours.
        const QString glowing = surface.emission > 0 ? place(surface.texture.emission) : QString();
        if (!glowing.isEmpty())
            mtl += QString("Ke %1 %1 %1\n").arg(number(surface.emission));
        else if (surface.emission > 0)
            mtl += QString("Ke %1 %2 %3\n")
                       .arg(number(color.redF() * surface.emission), number(color.greenF() * surface.emission),
                            number(color.blueF() * surface.emission));

        // The texture's images, beside the .mtl, as far as MTL goes: the
        // colour image, a normal map as map_Bump (which Blender and others
        // read as a normal map) and the roughness as the PBR extension's
        // map_Pr, the metal as its map_Pm, and what is clear as map_d. There is
        // no word for occlusion. An image that can't be read is left out, as the window
        // draws without it.
        const SceneTexture &texture = surface.texture;
        bool textured = false;
        if (texture.isSet()) {
            // One laid once isn't repeated past its edges.
            const QString clamp = liesOnce(texture.fit) ? "-clamp on " : "";
            const QString image = place(texture.image);
            textured = !image.isEmpty();
            if (textured)
                mtl += "map_Kd " + clamp + image + "\n";
            if (!glowing.isEmpty())
                mtl += "map_Ke " + clamp + glowing + "\n";
            else if (textured && surface.emission > 0)
                mtl += "map_Ke " + clamp + image + "\n";
            if (const QString normal = place(texture.normalMap()); !normal.isEmpty())
                mtl += "map_Bump " + clamp + normal + "\n";
            if (const QString rough = place(texture.roughnessMap()); !rough.isEmpty())
                mtl += "map_Pr " + clamp + rough + "\n";
            const QString metal = place(texture.metallic), clear = !texture.isClear() ? QString() : texture.opacity.isEmpty() ? place(texture.image) : placeClear(texture.opacity);
            if (!metal.isEmpty())
                mtl += "map_Pm " + clamp + metal + "\n";
            if (!clear.isEmpty())
                mtl += "map_d " + clamp + clear + "\n";
            textured = textured || !glowing.isEmpty() || !metal.isEmpty() || !clear.isEmpty()
                || (texture.image.isEmpty() && !(place(texture.normalMap()).isEmpty() && place(texture.roughnessMap()).isEmpty()));
        }
        return textured;
    };
    // The groups are named first, so that no part takes a name from one.
    QStringList groupNames;
    for (const SceneObject &object : objects)
        groupNames << uniqueName(object.name, &names);
    struct WrittenPart {
        MaterialPart part;
        QString name;
        bool textured;
    };
    QHash<QString, QVector<WrittenPart>> parts; // By the part's own name.
    // `s` holds until the next one, across objects as well as faces.
    QVector<int> saidGroups;
    bool saidSmooth = false;
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        const QString name = groupNames[row];
        const WornMaterials worn = wornMaterials(object);
        // What each of its materials is called, by the part.
        QHash<int, QString> materialNames;
        QHash<int, bool> imaged;
        for (const WornMaterial &one : worn.list) {
            if (one.part == 0) {
                materialNames.insert(0, name);
                imaged.insert(0, writeMaterial(one, name));
                continue;
            }
            const MaterialPart part{one.name, one.color, one.material};
            QVector<WrittenPart> &alike = parts[one.name];
            auto known = std::find_if(alike.cbegin(), alike.cend(), [&](const WrittenPart &other) { return other.part == part; });
            if (known == alike.cend()) {
                const QString called = uniqueName(one.name, &names);
                alike << WrittenPart{part, called, writeMaterial(one, called)};
                known = alike.cend() - 1;
            }
            materialNames.insert(one.part, known->name);
            imaged.insert(one.part, known->textured);
        }

        // Scale, then rotate, then translate, as Qt Quick 3D's Node does.
        const QQuaternion rotation = QQuaternion::fromEulerAngles(object.rotation);
        QMatrix4x4 model;
        model.translate(object.position);
        model.rotate(rotation);
        model.scale(object.scale);

        // Normals take the inverse transpose, which for a rotation after a
        // scale is the rotation after dividing by the scale: a sphere
        // squashed flat gets normals that point up and down, not sideways.
        // Written as the cofactor, scaled by the determinant's sign, so a
        // zero scale doesn't divide by zero and a mirror keeps normals out.
        const QVector3D s = object.scale;
        const float determinant = s.x() * s.y() * s.z();
        const float sign = determinant < 0 ? -1.0f : 1.0f;
        const QVector3D cofactor(s.y() * s.z() * sign, s.x() * s.z() * sign, s.x() * s.y() * sign);

        // What the window draws: the mesh with its modifiers applied.
        const PolyMesh mesh = evaluatedMesh(object);
        const int single = worn.list.first().part;
        const auto partOf = [&](qsizetype face) { return worn.ofFaces.isEmpty() ? single : worn.ofFaces[face]; };
        int current = mesh.faces.isEmpty() ? single : partOf(0);
        obj += "\no " + name + "\nusemtl " + materialNames[current] + "\n";
        for (const QVector3D &p : mesh.vertices) {
            const QVector3D v = model.map(p);
            obj += "v " + number(v.x()) + ' ' + number(v.y()) + ' ' + number(v.z()) + '\n';
        }
        // A normal for each corner, as drawn: shared along smooth faces and
        // split along sharp edges, as the object's shading chooses (drawnShading()). Each distinct one is written once.
        // The groups say that same split, so a reader that drops the normals keeps it.
        const Shading shading = drawnShading(object);
        const QVector<QVector<QVector3D>> corners = cornerNormals(mesh, shading);
        const QVector<QVector<int>> smoothGroups = smoothingGroups(mesh, shading);
        QVector<QVector<int>> normalOf(mesh.faces.size());
        QHash<QString, int> written;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
            for (const QVector3D &n : corners[f]) {
                QVector3D normal = rotation.rotatedVector(n * cofactor);
                // Squashed to a line or a point, a surface has no direction
                // left; keep the rotated one rather than writing a zero normal.
                if (normal.lengthSquared() < 1e-12f)
                    normal = rotation.rotatedVector(n);
                normal.normalize();
                const QString line = "vn " + number(normal.x()) + ' ' + number(normal.y()) + ' ' + number(normal.z()) + '\n';
                auto it = written.constFind(line);
                if (it == written.constEnd()) {
                    it = written.insert(line, normalBase + int(written.size()));
                    obj += line;
                }
                normalOf[f] << *it;
            }
        }
        // A textured surface's coordinates, as the window draws it: OBJ's V
        // runs up the image, as the window's does. Each distinct one is
        // written once. The mesh's own go along with or without an image.
        QVector<QVector<int>> texcoordOf(mesh.faces.size());
        QHash<QString, int> writtenTexcoords;
        const bool ownCoordinates = ownTextureCoordinates(mesh);
        for (const WornMaterial &one : worn.list) {
            if (!imaged[one.part] && !ownCoordinates)
                continue;
            const QVector<QVector<QVector2D>> uvs =
                textureCoordinates(mesh, textureMapping(object.kind, object.scale, one.material.texture));
            for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
                if (partOf(f) != one.part)
                    continue;
                for (const QVector2D &uv : uvs[f]) {
                    const QString line = "vt " + number(uv.x()) + ' ' + number(uv.y()) + '\n';
                    auto it = writtenTexcoords.constFind(line);
                    if (it == writtenTexcoords.constEnd()) {
                        it = writtenTexcoords.insert(line, texcoordBase + int(writtenTexcoords.size()));
                        obj += line;
                    }
                    texcoordOf[f] << *it;
                }
            }
        }
        // A mirroring scale turns the faces inside out, so they are wound
        // the other way to keep their front faces outside.
        const bool mirrored = determinant < 0;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
            const Face face = mesh.faces[f];
            if (partOf(f) != current) {
                current = partOf(f);
                obj += "usemtl " + materialNames[current] + '\n';
            }
            if (!saidSmooth || smoothGroups[f] != saidGroups) {
                obj += smoothLine(smoothGroups[f]);
                saidGroups = smoothGroups[f];
                saidSmooth = true;
            }
            QString line = "f";
            for (qsizetype i = 0; i < face.size(); ++i) {
                const qsizetype c = mirrored ? (face.size() - i) % face.size() : i;
                if (!texcoordOf[f].isEmpty())
                    line += QString(" %1/%2/%3").arg(base + face[c]).arg(texcoordOf[f][c]).arg(normalOf[f][c]);
                else
                    line += QString(" %1//%2").arg(base + face[c]).arg(normalOf[f][c]);
            }
            obj += line + '\n';
        }
        base += int(mesh.vertices.size());
        normalBase += int(written.size());
        texcoordBase += int(writtenTexcoords.size());
    }

    // Both files are written to temporary ones first and only then put in
    // place, so a failure leaves neither half-written.
    QSaveFile mtlFile(mtlPath), objFile(objPath);
    mtlFile.setDirectWriteFallback(false);
    objFile.setDirectWriteFallback(false);
    for (QSaveFile *file : {&mtlFile, &objFile}) {
        if (!file->open(QIODevice::WriteOnly)) {
            *detail = file->errorString();
            return false;
        }
    }
    if (mtlFile.write(mtl.toUtf8()) < 0) {
        *detail = mtlFile.errorString();
        return false;
    }
    if (objFile.write(obj.toUtf8()) < 0) {
        *detail = objFile.errorString();
        return false;
    }
    for (QSaveFile *file : {&mtlFile, &objFile}) {
        if (!file->commit()) {
            *detail = file->errorString();
            return false;
        }
    }
    return true;
}
