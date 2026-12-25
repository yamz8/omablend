// Objects of several materials (see materialparts.h) in the files other
// programs read: one mesh with a piece for each material in glTF, USD and OBJ,
// and the same object again when a glTF or an OBJ comes back.

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <QtMath>
#include <numeric>

#include "backend.h"
#include "cuts.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "leftout.h"
#include "materialparts.h"
#include "meshes.h"
#include "modifiers.h"
#include "objexport.h"
#include "objimport.h"
#include "picking.h"
#include "recipe.h"
#include "stlexport.h"
#include "texcoords.h"
#include "textureexport.h"
#include "usdexport.h"

namespace {
// Small images, as a builtin one takes a second to pack.
QString picture(const QString &name) {
    static const QTemporaryDir folder;
    const QString path = folder.filePath(name + ".png");
    if (!QFile::exists(path)) {
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(name == "brick" ? Qt::red : Qt::yellow);
        image.save(path);
    }
    return path;
}
MaterialPart part(const QString &name, const char *color, const QString &image = {}, float size = 0) {
    MaterialPart made;
    made.name = name;
    made.color = QColor(color);
    made.material.texture.image = image;
    made.material.texture.size = size;
    return made;
}
// A cube in its own red whose first face is Glass, and whose second and fourth
// are Oak planks, with a texture of another size than its own bricks.
SceneObject cube(int id = 1) {
    SceneObject object;
    object.id = id;
    object.key = QString("k%1").arg(id), object.meshId = "m", object.materialId = "s";
    object.name = QString("Box %1").arg(id);
    object.kind = "cube";
    object.color = QColor("#cc2211");
    object.material.texture.image = picture("brick");
    object.mesh = makePrimitive("cube");
    object.parts = {part("Glass", "#aaccff"), part("Oak", "#ffeedd", picture("wood"), 0.25f)};
    object.parts[0].material.metallic = 1;
    setPartOfFaces(&object.mesh, {0}, 1);
    setPartOfFaces(&object.mesh, {1, 3}, 2);
    return object;
}
SceneObject table() {
    SceneObject object = cube(7);
    object.name = "Table";
    object.parts.clear();
    object.mesh = makePrimitive("cube");
    Modifier wear;
    wear.type = Modifier::Recipe;
    QString why;
    wear.recipe = Recipe::read(QJsonDocument::fromJson(QByteArray(
        "{'name':'Table','materials':{'Wood':{'color':'#8a5a3c','texture':{'image':'builtin:wood'}},'Steel':{'color':'#999999','metallic':1}},"
        "'nodes':{'top':{'node':'cube','size':[2,0.1,1]},'leg':{'node':'cube','size':[0.1,1,0.1],'at':[0,-0.5,0]},"
        "'wood':{'node':'paint','of':'top','material':'Wood'},'steel':{'node':'paint','of':'leg','material':'Steel'},"
        "'table':{'node':'join','of':['wood','steel']}},'result':'table'}").replace('\'', '"')).object(), &why);
    object.modifiers = {wear};
    return object;
}

// A .glb taken apart.
struct Glb {
    explicit Glb(const QByteArray &file) {
        const quint32 length = qFromLittleEndian<quint32>(file.constData() + 12);
        root = QJsonDocument::fromJson(file.mid(20, length)).object();
        bin = file.mid(28 + length);
    }
    QJsonArray list(const char *key) const { return root.value(key).toArray(); }
    QJsonObject at(const char *key, int index) const { return list(key)[index].toObject(); }
    QJsonArray primitives(int node) const {
        return at("meshes", at("nodes", node).value("mesh").toInt(-1)).value("primitives").toArray();
    }
    QString materialName(const QJsonValue &primitive) const {
        return at("materials", primitive.toObject().value("material").toInt()).value("name").toString();
    }
    QVector<float> floats(int accessor) const {
        const QJsonObject entry = at("accessors", accessor);
        const int width = entry.value("type").toString() == "VEC3" ? 3 : 2;
        const qint64 from = at("bufferViews", entry.value("bufferView").toInt()).value("byteOffset").toInteger();
        QVector<float> out(entry.value("count").toInt() * width);
        for (qsizetype i = 0; i < out.size(); ++i) {
            const quint32 bits = qFromLittleEndian<quint32>(bin.constData() + from + 4 * i);
            memcpy(&out[i], &bits, 4);
        }
        return out;
    }
    QJsonObject root;
    QByteArray bin;
};

QByteArray usda(const QVector<SceneObject> &objects, QStringList *leftOut = nullptr) {
    QByteArray text;
    sendUsda([&](QByteArrayView piece) { return text.append(piece), true; }, objects, {},
             [](const QString &image) { return QFileInfo(image).fileName(); }, leftOut);
    return text;
}

// What each triangle looks like, by where its middle is in the world: the part's
// name, the colour, and how much of a metal it is.
QMap<QString, QString> looksOf(const SceneObject &object, bool names = true) {
    QMap<QString, QString> looks;
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector<MaterialPart> parts = shownParts(object);
    const QVector<int> ofFaces = partOfFaces(mesh, parts.size());
    const QQuaternion turn = QQuaternion::fromEulerAngles(object.rotation);
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const int worn = ofFaces.value(f);
        const QColor color = worn ? parts[worn - 1].color : object.color;
        const QString look = (names && worn ? parts[worn - 1].name : QString()) + color.name(QColor::HexArgb);
        for (const std::array<int, 3> &triangle : faceTriangles(mesh, f)) {
            QVector3D middle;
            for (int corner : triangle)
                middle += (object.position + turn.rotatedVector(object.scale * mesh.vertices[corner])) / 3;
            looks.insert(QString("%1 %2 %3").arg(qRound(middle.x() * 100)).arg(qRound(middle.y() * 100)).arg(qRound(middle.z() * 100)), look);
        }
    }
    return looks;
}
} // namespace

class PartExportTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;

    QString write(const QString &name, const QByteArray &bytes) {
        QFile file(m_folder.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() ? file.fileName() : QString();
    }
    QByteArray read(const QString &name) {
        QFile file(m_folder.filePath(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
    // The .obj and the .mtl.
    QPair<QByteArray, QByteArray> obj(const QVector<SceneObject> &objects) {
        QString detail;
        if (!writeObj(objects, m_folder.filePath("out.obj"), &detail))
            qWarning().noquote() << detail;
        return {read("out.obj"), read("out.mtl")};
    }

private slots:
    // Parts that no face wears change nothing in any file.
    void oneMaterialIsAsBefore() {
        SceneObject plain = cube();
        plain.parts.clear();
        plain.mesh = makePrimitive("cube");
        SceneObject parted = plain;
        parted.parts = cube().parts;
        QCOMPARE(glbBytes({parted}), glbBytes({plain}));
        QCOMPARE(usda({parted}), usda({plain}));
        QVERIFY(!usda({plain}).contains("GeomSubset"));
        QCOMPARE(obj({parted}), obj({plain}));
        QCOMPARE(obj({plain}).first.count("usemtl"), 1);
        const Glb glb(glbBytes({plain}));
        QCOMPARE(glb.primitives(0).size(), 1);
        QCOMPARE(glb.materialName(glb.primitives(0)[0]), QString("Box 1"));
        QVERIFY(!glb.at("materials", 0).contains("extras"));
    }

    void stlIsUnaffected() {
        SceneObject plain = cube();
        plain.parts.clear();
        plain.mesh = withoutParts(plain.mesh);
        int with = 0, without = 0;
        QCOMPARE(stlBytes({cube()}, &with), stlBytes({plain}, &without));
        QCOMPARE(with, 12);
        QCOMPARE(without, 12);
    }

    void gltfHasAPrimitiveForEachMaterial() {
        SceneObject box = cube();
        box.scale = {2, 1, 1};
        GltfCounts counts;
        const Glb glb(glbBytes({box}, &counts));
        QCOMPARE(glb.list("nodes").size(), 1);
        QCOMPARE(glb.list("meshes").size(), 1);
        QCOMPARE(counts.triangles, 12);
        QCOMPARE(counts.materials, 3);
        const QJsonArray primitives = glb.primitives(0);
        QCOMPARE(primitives.size(), 3);
        const WornMaterials worn = wornMaterials(box);
        const QStringList names{"Box 1", "Glass", "Oak"};
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(glb.materialName(primitives[i]), names[i]);
            const QJsonObject attributes = primitives[i].toObject().value("attributes").toObject();
            // The glass has no image, and needs no coordinates.
            QCOMPARE(attributes.contains("TEXCOORD_0"), i != 1);
            const SceneTexture &texture = worn.list[i].material.texture;
            const Mesh whole = texture.isSet() ? triangulateTextured(box.mesh, Shading::Auto, textureMapping(box.kind, box.scale, texture))
                                               : triangulate(box.mesh, Shading::Auto);
            const Mesh piece = trianglesOfPart(whole, worn.ofFaces, worn.list[i].part);
            const QVector<float> positions = glb.floats(attributes.value("POSITION").toInt());
            QCOMPARE(positions.size(), piece.positions.size() * 3);
            if (i == 1)
                continue;
            const QVector<float> uvs = glb.floats(attributes.value("TEXCOORD_0").toInt());
            QCOMPARE(uvs.size(), piece.texcoords.size() * 2);
            for (qsizetype v = 0; v < piece.texcoords.size(); ++v) {
                QCOMPARE(uvs[2 * v], piece.texcoords[v].x());
                QCOMPARE(uvs[2 * v + 1], 1 - piece.texcoords[v].y());
            }
        }
        // Each has its own image: of the bricks and of the wood.
        const auto imageOf = [&](int i) {
            const QJsonObject pbr = glb.at("materials", primitives[i].toObject().value("material").toInt()).value("pbrMetallicRoughness").toObject();
            return glb.at("images", glb.at("textures", pbr.value("baseColorTexture").toObject().value("index").toInt()).value("source").toInt())
                .value("name").toString();
        };
        QCOMPARE(imageOf(0), QString("brick"));
        QCOMPARE(imageOf(2), QString("wood"));
    }

    // On a smooth surface the pieces meet with the same normals.
    void normalsRunOnAcrossTheSeam() {
        SceneObject ball = cube();
        ball.kind = "sphere";
        ball.material.texture = {};
        ball.parts = {part("Half", "#00ff00")};
        ball.mesh = makePrimitive("sphere");
        QVector<int> half(ball.mesh.faces.size() / 2);
        std::iota(half.begin(), half.end(), 0);
        setPartOfFaces(&ball.mesh, half, 1);
        const Glb glb(glbBytes({ball}));
        QCOMPARE(glb.primitives(0).size(), 2);
        QHash<QString, QVector3D> normals;
        int met = 0;
        for (const QJsonValue &primitive : glb.primitives(0)) {
            const QJsonObject attributes = primitive.toObject().value("attributes").toObject();
            const QVector<float> p = glb.floats(attributes.value("POSITION").toInt()), n = glb.floats(attributes.value("NORMAL").toInt());
            for (qsizetype i = 0; i < p.size(); i += 3) {
                const QString key = QString("%1 %2 %3").arg(p[i]).arg(p[i + 1]).arg(p[i + 2]);
                const QVector3D normal(n[i], n[i + 1], n[i + 2]);
                if (normals.contains(key)) {
                    ++met;
                    QVERIFY((normals[key] - normal).length() < 1e-5f);
                }
                normals.insert(key, normal);
            }
        }
        QVERIFY(met > 8);
    }

    void gltfSharesWhatIsAlike() {
        SceneObject second = cube(2), third = cube(3);
        third.parts[0].color = QColor("#00ff00");
        const Glb glb(glbBytes({cube(), second, third}));
        const auto meshOf = [&](int node) { return glb.at("nodes", node).value("mesh").toInt(-1); };
        QCOMPARE(meshOf(0), meshOf(1));
        QVERIFY(meshOf(0) != meshOf(2));
        QCOMPARE(glb.list("meshes").size(), 2);
        // Its shape is still the others', piece by piece.
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(glb.primitives(0)[i].toObject().value("attributes"), glb.primitives(2)[i].toObject().value("attributes"));
            QCOMPARE(glb.primitives(0)[i].toObject().value("indices"), glb.primitives(2)[i].toObject().value("indices"));
        }
        QCOMPARE(glb.list("materials").size(), 4);
        // Two called Glass can't both be.
        QCOMPARE(glb.materialName(glb.primitives(2)[1]), QString("Glass 2"));
    }

    // What has children has its size in its mesh, every piece of it.
    void aParentsPiecesAllHaveItsSize() {
        SceneObject box = cube(), child = cube(2);
        box.scale = {3, 1, -1};
        child.parent = 1;
        child.position = {0, 2, 0};
        const QString path = write("nested.glb", glbBytes({box, child}));
        ObjImport model;
        QVERIFY(readGltf(path, &model));
        QCOMPARE(model.objects.size(), 2);
        QCOMPARE(model.objects[0].scale, QVector3D(1, 1, 1));
        QCOMPARE(looksOf(model.objects[0]), looksOf(box));
        QCOMPARE(looksOf(model.objects[1]), looksOf(child));
    }

    void aRecipesMaterialsAreInEveryFile() {
        const SceneObject object = table();
        QCOMPARE(wornMaterials(object).list.size(), 2);
        const Glb glb(glbBytes({object}));
        QCOMPARE(glb.primitives(0).size(), 2);
        QCOMPARE(glb.materialName(glb.primitives(0)[0]), QString("Wood"));
        QCOMPARE(glb.materialName(glb.primitives(0)[1]), QString("Steel"));
        const QByteArray usd = usda({object});
        QCOMPARE(usd.count("def GeomSubset"), 2);
        // Its own material is on no face, so it isn't there.
        QCOMPARE(usd.count("def Material"), 2);
        QVERIFY(usd.contains("def Material \"Material_s_Wood\""));
        const auto [text, library] = obj({object});
        QCOMPARE(library.count("newmtl"), 2);
        QCOMPARE(text.count("\nusemtl Wood\n"), 1);
        QCOMPARE(text.count("\nusemtl Steel\n"), 1);
        // And come back as parts, of an object that is itself of neither.
        ObjImport model;
        QVERIFY(readGltf(write("table.glb", glbBytes({object})), &model));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].parts.size(), 2);
        QCOMPARE(looksOf(model.objects[0]), looksOf(object));
    }

    // One of another colour joined in, live and undrawn itself.
    void aJoinedSolidIsInEveryFile() {
        SceneObject body = cube(1), knob = cube(2);
        body.parts.clear(), body.mesh = makePrimitive("cube"), body.material = {}, body.color = QColor("#00ff00"), body.name = "Body";
        knob.name = "Knob", knob.color = QColor("#ff00ff"), knob.position = {0.5f, 0, 0}, knob.scale = {0.5f, 0.5f, 0.5f};
        knob.meshId = "n", knob.materialId = "t";
        Modifier join;
        join.type = Modifier::Boolean, join.how = BooleanKind::Union, join.with = knob.key;
        body.modifiers = {join};
        QVector<SceneObject> objects{body, knob};
        settleCuts(&objects);
        QVERIFY(objects[1].tool);
        // The knob's glass and planks are seen, and what is its own.
        QCOMPARE(wornMaterials(objects[0]).list.size(), 4);
        const QVector<SceneObject> shown{objects[0]};
        const Glb glb(glbBytes(shown));
        QStringList names;
        for (const QJsonValue &one : glb.primitives(0))
            names << glb.materialName(one);
        names.sort();
        QCOMPARE(names, (QStringList{"Body", "Glass", "Knob", "Oak"}));
        const QByteArray usd = usda(shown);
        QCOMPARE(usd.count("def GeomSubset"), 4);
        QCOMPARE(usd.count("def Material \""), 4);
        const auto [text, library] = obj(shown);
        QCOMPARE(library.count("newmtl"), 4);
        QVERIFY(text.contains("\nusemtl Knob\n"));
        ObjImport model;
        QVERIFY(readGltf(write("joined.glb", glbBytes(shown)), &model));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].parts.size(), 3);
    }

    void usdBindsTheFacesOfEach() {
        SceneObject box = cube();
        Track track;
        track.channel = Channel::Color;
        track.keys = {Key{1, {1, 0, 0}}, Key{10, {0, 1, 0}}};
        box.tracks = {track};
        QStringList leftOut;
        const QByteArray usd = usda({box}, &leftOut);
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(usd.count("def Mesh"), 1);
        QCOMPARE(usd.count("def GeomSubset"), 3);
        QCOMPARE(usd.count("uniform token familyName = \"materialBind\""), 3);
        QVERIFY(usd.contains("indices = [2, 4, 5]"));
        QVERIFY(usd.contains("indices = [0]"));
        QVERIFY(usd.contains("indices = [1, 3]"));
        for (const char *name : {"Material_of_0", "Material_s_Glass", "Material_s_Oak"}) {
            QCOMPARE(usd.count(QByteArray("def Material \"") + name + '"'), 1);
            QVERIFY(usd.contains(QByteArray("rel material:binding = </Scene/Materials/") + name + '>'));
        }
        // Each piece is there once, with what it is of.
        QCOMPARE(usd.count("\"Part_1\""), 1);
        QVERIFY(!usd.contains("over "));
        // The numbers of the faces are said once, by the subsets.
        QVERIFY(!usd.contains("primvars:material"));
        // The object's own changes with its keys, and its parts don't.
        const qsizetype own = usd.indexOf("def Material \"Material_of_0\""), glass = usd.indexOf("def Material \"Material_s_Glass\"");
        QVERIFY(own >= 0 && own < glass);
        QVERIFY(usd.mid(own, glass - own).contains("timeSamples"));
        QVERIFY(!usd.mid(glass, usd.indexOf("def Xform \"Box") - glass).contains("timeSamples"));

        // Each face's coordinates are as its own texture lies.
        static const QRegularExpression st("primvars:st = \\[(.*?)\\]");
        const QStringList corners = st.match(QString::fromLatin1(usd)).captured(1).split("), (");
        QCOMPARE(corners.size(), 24);
        const auto bricks = textureCoordinates(box.mesh, textureMapping(box.kind, box.scale, box.material.texture)),
                   oak = textureCoordinates(box.mesh, textureMapping(box.kind, box.scale, box.parts[1].material.texture));
        for (int face : {1, 2, 3, 4, 5})
            for (int c = 0; c < 4; ++c) {
                const QStringList at = QString(corners[4 * face + c]).remove('(').remove(')').split(", ");
                const QVector2D is(at[0].toFloat(), at[1].toFloat());
                QVERIFY((is - (face == 1 || face == 3 ? oak : bricks)[face][c]).length() < 1e-5f);
            }
    }

    void usdSharesTheMeshAndNotTheMaterials() {
        SceneObject second = cube(2);
        second.materialId = "t";
        second.parts[0].color = QColor("#00ff00");
        const QByteArray usd = usda({cube(), second});
        // The mesh and its pieces once, and what each piece is of twice.
        QCOMPARE(usd.count("faceVertexIndices"), 1);
        QCOMPARE(usd.count("def GeomSubset"), 3);
        QCOMPARE(usd.count("over \"Part_1\""), 2);
        QVERIFY(usd.contains("rel material:binding = </Scene/Materials/Material_s_Glass>"));
        QVERIFY(usd.contains("rel material:binding = </Scene/Materials/Material_t_Glass>"));
    }

    void objChangesMaterialWithTheFaces() {
        SceneObject second = cube(2), oak = cube(3);
        second.parts[0].color = QColor("#00ff00");
        oak.name = "Oak";
        oak.parts.clear();
        oak.mesh = makePrimitive("cube");
        const auto [text, library] = obj({cube(), second, oak});
        QStringList used;
        for (const QByteArray &line : text.split('\n'))
            if (line.startsWith("usemtl ") || line.startsWith("f "))
                used << (line.startsWith("f ") ? QString("f") : QString::fromUtf8(line.mid(7)));
        // The name of the object called Oak is its own material's.
        QCOMPARE(used.mid(0, 11), (QStringList{"Glass", "f", "Oak_2", "f", "Box_1", "f", "Oak_2", "f", "Box_1", "f", "f"}));
        QCOMPARE(used.mid(11, 1), QStringList{"Glass_2"});
        QCOMPARE(library.count("newmtl"), 6);
        QCOMPARE(library.count("newmtl Oak_2\n"), 1);
        QVERIFY(library.contains("map_Kd wood.png"));
        QVERIFY(library.contains("map_Kd brick.png"));
        // Faces without an image have no coordinates.
        QCOMPARE(text.count("//"), 8);
    }

    void gltfComesBackAsItWent() {
        SceneObject box = cube(), same = cube(2);
        box.position = {1, 2, 3};
        box.rotation = {0, 30, 0};
        same.parts[0].color = QColor("#8000ff00");
        same.parts[0].material.layers.subsurface = 0.5f;
        ObjImport model;
        QStringList leftOut;
        QVERIFY(readGltf(write("round.glb", glbBytes({box, same})), &model, nullptr, &leftOut));
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(model.objects.size(), 2);
        const QVector<SceneObject> were{box, same};
        for (int i = 0; i < 2; ++i) {
            const SceneObject &is = model.objects[i], &was = were[i];
            QCOMPARE(is.name, was.name);
            QCOMPARE(is.color, was.color);
            QCOMPARE(is.parts.size(), 2);
            for (int p = 0; p < 2; ++p) {
                QCOMPARE(is.parts[p].name, was.parts[p].name);
                QCOMPARE(is.parts[p].color, was.parts[p].color);
                QCOMPARE(is.parts[p].material.metallic, was.parts[p].material.metallic);
                QCOMPARE(is.parts[p].material.layers, was.parts[p].material.layers);
                QCOMPARE(is.parts[p].material.texture.isSet(), was.parts[p].material.texture.isSet());
            }
            QCOMPARE(is.mesh.vertices.size(), 8);
            QCOMPARE(looksOf(is), looksOf(was));
        }
        // Once more, and nothing else has changed.
        const QVector<SceneObject> first = model.objects;
        QVERIFY(readGltf(write("again.glb", glbBytes({first[0]})), &model));
        QCOMPARE(looksOf(model.objects[0]), looksOf(first[0]));
    }

    void objComesBackAsItWent() {
        SceneObject box = cube(), second = cube(2);
        box.position = {1, 2, 3};
        box.scale = {1, 2, -1};
        second.name = "Crate";
        obj({box, second});
        const ObjImport model = readObj(m_folder.filePath("out.obj"));
        QVERIFY(model.ok());
        QCOMPARE(model.leftOut, QStringList());
        QCOMPARE(model.objects.size(), 2);
        QCOMPARE(looksOf(model.objects[0]), looksOf(box));
        QCOMPARE(looksOf(model.objects[1]), looksOf(second));
        QCOMPARE(partOfFaces(model.objects[1].mesh, 2), partOfFaces(second.mesh, 2));
        QCOMPARE(model.objects[1].mesh.faces.size(), 6);
    }

    // From another program nothing is named as its object: the first one that
    // is used is the object's own.
    void anObjFromElsewhere() {
        write("a.mtl", "newmtl Blue\nKd 0 0 1\nnewmtl Green\nKd 0 1 0\nnewmtl Red\nKd 1 0 0\n");
        const QString path = write("a.obj", "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\no Sign\nusemtl Red\nf 1 2 3\nusemtl Lost\nf 1 3 4\n"
                                            "usemtl Green\nf 1 2 4\nusemtl Blue\nf 2 3 4\nusemtl Red\nf 4 3 2\n");
        const ObjImport model = readObj(path);
        QCOMPARE(model.objects.size(), 1);
        const SceneObject &sign = model.objects[0];
        QCOMPARE(sign.color, QColor(255, 0, 0));
        QCOMPARE(sign.parts.size(), 3);
        QCOMPARE(sign.parts[0].name, QString("Blue"));
        QCOMPARE(sign.parts[0].color, QColor(0, 0, 255));
        QCOMPARE(sign.parts[1].name, QString("Green"));
        QCOMPARE(sign.parts[2].name, QString("Lost"));
        QCOMPARE(partOfFaces(sign.mesh, 3), (QVector<int>{0, 3, 2, 1, 0}));
    }

    void moreThanAnObjectMayHave() {
        QByteArray text = "o Quilt\nv 0 0 0\nv 1 0 0\nv 1 1 0\n";
        for (int i = 0; i < maxMaterialParts + 3; ++i)
            text += "usemtl m" + QByteArray::number(i) + "\nf 1 2 3\n" + (i == 1 ? "" : "f 1 2 3\n");
        const ObjImport model = readObj(write("many.obj", text));
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].parts.size(), maxMaterialParts);
        // The least used gives way, and of those alike the last.
        QCOMPARE(partNamed(model.objects[0].parts, "m1"), -1);
        QVERIFY(partNamed(model.objects[0].parts, "m2") >= 0);
        QCOMPARE(partNamed(model.objects[0].parts, QString("m%1").arg(maxMaterialParts + 2)), -1);
        QCOMPARE(model.leftOut.size(), 1);
        QVERIFY(model.leftOut[0].contains("\"Quilt\"") && model.leftOut[0].contains("64"));
    }

    void aPartsMissingImageIsSaid() {
        SceneObject box = cube();
        box.parts[1].material.texture.image = m_folder.filePath("gone.png");
        QCOMPARE(missingImages({box}, m_folder.path()), QStringList{"Box 1's part Oak's texture image gone.png is missing"});
    }

    // A backslash at the end of a line joins the next one to it, which left a
    // file no program could read past that name.
    void objNamesHoldTheirLines() {
        SceneObject odd = cube(), hashed = cube(2), last = cube(3);
        for (SceneObject *object : {&odd, &hashed, &last}) {
            object->parts.clear();
            object->mesh = makePrimitive("cube");
        }
        odd.name = "Back\\", hashed.name = "#1 of 2", last.name = "Part #2";
        const auto [text, library] = obj({odd, hashed, last});
        QVERIFY(!text.contains('\\') && !library.contains('\\'));
        const ObjImport model = readObj(m_folder.filePath("out.obj"));
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 3);
        QCOMPARE(model.objects[0].name, QString("Back_"));
        QCOMPARE(model.objects[1].name, QString("_1_of_2"));
        QCOMPARE(model.objects[2].name, QString("Part_#2"));
        for (const SceneObject &object : model.objects)
            QCOMPARE(object.mesh.faces.size(), 6);
    }

    void objMaterialsComeBack() {
        SceneObject box = cube();
        SurfaceMaterial &own = box.material;
        own.roughness = 0.25f, own.metallic = 0.75f, own.emission = 2;
        SurfaceMaterial &glass = box.parts[0].material;
        glass.metallic = 0, glass.transmission = 0.5f, glass.ior = 1.33f, glass.roughness = 0.125f;
        glass.layers.clearcoat = 0.5f, glass.layers.clearcoatRoughness = 0.25f, glass.layers.sheen = 0.75f;
        obj({box});
        const ObjImport model = readObj(m_folder.filePath("out.obj"));
        QVERIFY(model.ok());
        QCOMPARE(model.leftOut, QStringList());
        const SceneObject &back = model.objects[0];
        QCOMPARE(back.color, box.color);
        QCOMPARE(back.material.roughness, 0.25f);
        QCOMPARE(back.material.metallic, 0.75f);
        QVERIFY(std::abs(back.material.emission - 2) < 0.001f);
        QVERIFY(back.material.texture.isSet());
        QCOMPARE(back.parts.size(), 2);
        QCOMPARE(back.parts[0].color, box.parts[0].color);
        QCOMPARE(back.parts[0].material, glass);
        QVERIFY(back.parts[1].material.texture.isSet());
        QCOMPARE(back.parts[1].color, box.parts[1].color);
        QCOMPARE(model.images.size(), 2);
    }

    void whatObjAndStlLackIsSaid() {
        SceneObject plain;
        plain.name = "Plain", plain.kind = "cube", plain.mesh = makePrimitive("cube");
        QCOMPARE(objLeftOut({plain}), QStringList());
        QCOMPARE(stlLeftOut({plain}), QStringList());
        SceneObject lamp, unseen = plain, moving = plain, tinted = cube();
        lamp.name = "Lamp", lamp.kind = "point";
        unseen.name = "Unseen", unseen.visible = false;
        moving.name = "Moving";
        moving.tracks << Track{Channel::Position, {{1, {0, 0, 0}, Ease::Linear}, {10, {1, 0, 0}, Ease::Linear}}};
        const QVector<SceneObject> all{plain, lamp, unseen, moving, tinted};
        const QStringList stl = stlLeftOut(all), said = objLeftOut(all);
        QCOMPARE(stl, QStringList({"STL has no lights or cameras, so these are left out: \"Lamp\".",
                                   "STL can't move; these are as they are at rest: \"Moving\".",
                                   "Hidden objects are in the STL, where nothing hides them: \"Unseen\"."}));
        QCOMPARE(said.size(), 4);
        QVERIFY(said[0].startsWith("OBJ has no lights"));
        QVERIFY(said[3].contains("untinted") && said[3].endsWith(": \"Box 1\"."));
    }
};

QTEST_MAIN(PartExportTests)
#include "partexport_tests.moc"
