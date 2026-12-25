#include "renderpasses.h"

#include <QSet>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

namespace {
const QByteArray manifest = "omablend";

struct Layer {
    QVector<float> RenderPasses::*values;
    QVector<QByteArray> channels;
    bool half;
};
const QVector<Layer> &layers() {
    static const QVector<Layer> list{
        {&RenderPasses::light, {"R", "G", "B", "A"}, true},
        {&RenderPasses::albedo, {"albedo.R", "albedo.G", "albedo.B"}, true},
        {&RenderPasses::normal, {"normal.X", "normal.Y", "normal.Z"}, true},
        {&RenderPasses::position, {"position.X", "position.Y", "position.Z"}, false},
        {&RenderPasses::depth, {"depth.Z"}, false},
    };
    return list;
}
struct Numbers {
    QVector<int> RenderPasses::*values;
    QByteArray channel;
};
const QVector<Numbers> &numbers() {
    static const QVector<Numbers> list{{&RenderPasses::object, "objectId.X"}, {&RenderPasses::material, "materialId.X"}};
    return list;
}
} // namespace

void RenderPasses::count() {
    QHash<int, SeenObject *> by;
    for (SeenObject &seen : objects)
        by.insert(seen.number, &seen);
    QSet<QPair<int, int>> worn; // Each object seen, with each material it is seen in.
    SeenObject *last = nullptr;
    int lastMaterial = 0;
    for (qsizetype i = 0; i < object.size(); ++i) {
        const int number = object[i];
        if (number <= 0)
            continue;
        // Most pixels have the object of the one before.
        const bool same = last && last->number == number;
        if (!same)
            last = by.value(number);
        if (!last)
            continue;
        if (!same || lastMaterial != material.value(i))
            worn.insert({number, lastMaterial = material.value(i)});
        ++last->pixels;
        last->box |= QRect(int(i % size.width()), int(i / size.width()), 1, 1);
    }
    objects.removeIf([](const SeenObject &seen) { return seen.pixels == 0; });
    for (SeenMaterial &seen : materials) {
        seen.objects.clear();
        for (const SeenObject &object : std::as_const(objects))
            if (worn.contains({object.number, seen.number}))
                seen.objects << object.number;
    }
    materials.removeIf([](const SeenMaterial &seen) { return seen.objects.isEmpty(); });
    for (SeenObject &seen : objects)
        if (!worn.contains({seen.number, seen.material}))
            for (const SeenMaterial &other : std::as_const(materials))
                if (other.objects.contains(seen.number)) {
                    seen.material = other.number;
                    break;
                }
}

QJsonObject RenderPasses::toJson() const {
    QJsonArray seenObjects, seenMaterials;
    for (const SeenObject &seen : objects)
        seenObjects << QJsonObject{{"number", seen.number},
                                   {"index", seen.number - 1},
                                   {"name", seen.name},
                                   {"id", seen.key},
                                   {"material", seen.material},
                                   {"pixels", seen.pixels},
                                   {"box", QJsonArray{seen.box.x(), seen.box.y(), seen.box.width(), seen.box.height()}}};
    for (const SeenMaterial &seen : materials) {
        QJsonArray users;
        for (const int number : seen.objects)
            users << number;
        QJsonObject entry{{"number", seen.number}, {"id", seen.key}, {"color", seen.color.name()}, {"objects", users}};
        if (!seen.name.isEmpty())
            entry.insert("name", seen.name);
        seenMaterials << entry;
    }
    return {{"objects", seenObjects}, {"materials", seenMaterials}};
}

ExrFile::Image RenderPasses::toImage() const {
    ExrFile::Image image;
    image.size = size;
    const qsizetype count = qsizetype(size.width()) * size.height();
    for (const Layer &layer : layers()) {
        const QVector<float> &values = this->*layer.values;
        const qsizetype step = layer.channels.size();
        for (qsizetype c = 0; c < step; ++c) {
            ExrFile::Channel channel{layer.channels[c], layer.half, QVector<float>(count)};
            float *to = channel.values.data();
            for (qsizetype i = 0; i < count; ++i)
                to[i] = values[i * step + c];
            image.channels << channel;
        }
    }
    // As plain numbers, not as the format's own whole ones, which few
    // compositors take.
    for (const Numbers &pass : numbers()) {
        const QVector<int> &values = this->*pass.values;
        image.channels << ExrFile::Channel{pass.channel, false, QVector<float>(values.cbegin(), values.cend())};
    }
    image.texts.insert(manifest, QJsonDocument(toJson()).toJson(QJsonDocument::Compact));
    return image;
}

bool RenderPasses::fromImage(const ExrFile::Image &image, RenderPasses *passes, QString *error) {
    const auto fail = [&] {
        *error = "It has no render passes of Omablend's; make it with: omablend render <scene> <out.png> --traced --passes";
        return false;
    };
    const QJsonDocument document = QJsonDocument::fromJson(image.texts.value(manifest));
    if (!document.isObject())
        return fail();
    RenderPasses made;
    made.size = image.size;
    const qsizetype count = qsizetype(made.size.width()) * made.size.height();
    for (const Layer &layer : layers()) {
        const qsizetype step = layer.channels.size();
        QVector<float> &values = made.*layer.values;
        values.resize(count * step);
        float *to = values.data();
        for (qsizetype c = 0; c < step; ++c) {
            const QVector<float> *channel = image.channel(layer.channels[c]);
            if (!channel)
                return fail();
            for (qsizetype i = 0; i < count; ++i)
                to[i * step + c] = channel->at(i);
        }
    }
    for (const Numbers &pass : numbers()) {
        const QVector<float> *channel = image.channel(pass.channel);
        if (!channel)
            return fail();
        QVector<int> &values = made.*pass.values;
        values.reserve(count);
        // Another tool may have written anything there.
        for (const float value : *channel)
            values << (value >= 0 && value < 1e9f ? qRound(value) : 0);
    }
    for (const QJsonValue &value : document.object().value("objects").toArray()) {
        const QJsonArray box = value["box"].toArray();
        made.objects << SeenObject{value["number"].toInt(), value["material"].toInt(), value["name"].toString(), value["id"].toString(),
                                   value["pixels"].toInteger(),
                                   QRect(box.at(0).toInt(), box.at(1).toInt(), box.at(2).toInt(), box.at(3).toInt())};
    }
    for (const QJsonValue &value : document.object().value("materials").toArray()) {
        SeenMaterial seen{value["number"].toInt(), value["id"].toString(), QColor(value["color"].toString()), {}, value["name"].toString()};
        for (const QJsonValue &user : value["objects"].toArray())
            seen.objects << user.toInt();
        made.materials << seen;
    }
    *passes = std::move(made);
    return true;
}

QString RenderPasses::pathBeside(const QString &picture) {
    const QFileInfo info(picture);
    return picture.chopped(info.suffix().size()) + "exr";
}
