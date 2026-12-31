// Adapted from Omacut's src/portalfilepicker.cpp (https://github.com/omacom/omacut,
// MIT License, Copyright (c) 2026 David Heinemeier Hansson): the same request
// handling, with Omablend's filters and a canceled() answer for a dismissed
// dialog, and without the export quality choice.

#include "portalfilepicker.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>

namespace {
struct PortalFilterRule {
    uint type;
    QString pattern;
};

using PortalFilterRules = QList<PortalFilterRule>;

struct PortalFileFilter {
    QString name;
    PortalFilterRules rules;
};

using PortalFileFilters = QList<PortalFileFilter>;

QDBusArgument &operator<<(QDBusArgument &argument, const PortalFilterRule &rule) {
    argument.beginStructure();
    argument << rule.type << rule.pattern;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalFilterRule &rule) {
    argument.beginStructure();
    argument >> rule.type >> rule.pattern;
    argument.endStructure();
    return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const PortalFileFilter &filter) {
    argument.beginStructure();
    argument << filter.name << filter.rules;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalFileFilter &filter) {
    argument.beginStructure();
    argument >> filter.name >> filter.rules;
    argument.endStructure();
    return argument;
}

void registerPortalFilterTypes() {
    static const bool registered = [] {
        qDBusRegisterMetaType<PortalFilterRule>();
        qDBusRegisterMetaType<PortalFilterRules>();
        qDBusRegisterMetaType<PortalFileFilter>();
        qDBusRegisterMetaType<PortalFileFilters>();
        return true;
    }();
    Q_UNUSED(registered);
}

QString portalToken() {
    return QStringLiteral("omablend_%1").arg(QRandomGenerator::global()->generate());
}

QByteArray portalPathBytes(const QString &path) {
    QByteArray bytes = path.toUtf8();
    bytes.append('\0');
    return bytes;
}
}

PortalFilePicker::PortalFilePicker(QObject *parent) : FilePicker(parent) {
    registerPortalFilterTypes();
}

PortalFilePicker::~PortalFilePicker() {
    closePendingRequest();
}

void PortalFilePicker::openScene(const QString &folder) {
    const PortalFileFilter scenes{tr("Omablend scenes"), {{0, QStringLiteral("*.omablend")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Open"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("multiple"), false);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(folder));
    options.insert(QStringLiteral("filters"),
                   QVariant::fromValue(PortalFileFilters{scenes, {tr("All files"), {{0, QStringLiteral("*")}}}}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(scenes));
    requestFile(QStringLiteral("OpenFile"), tr("Open Scene"), options);
}

void PortalFilePicker::saveScene(const QString &suggestedPath) {
    const QFileInfo target(suggestedPath);
    const PortalFileFilter scenes{tr("Omablend scenes"), {{0, QStringLiteral("*.omablend")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Save"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(PortalFileFilters{scenes}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(scenes));
    requestFile(QStringLiteral("SaveFile"), tr("Save Scene"), options);
}

void PortalFilePicker::exportObj(const QString &suggestedPath) {
    const QFileInfo target(suggestedPath);
    const PortalFileFilter obj{tr("Wavefront OBJ"), {{0, QStringLiteral("*.obj")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Export"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(PortalFileFilters{obj}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(obj));
    requestFile(QStringLiteral("SaveFile"), tr("Export OBJ"), options);
}

void PortalFilePicker::importModel(const QString &folder) {
    const PortalFileFilter models{tr("3D models"),
                                  {{0, QStringLiteral("*.glb")},
                                   {0, QStringLiteral("*.gltf")},
                                   {0, QStringLiteral("*.fbx")},
                                   {0, QStringLiteral("*.usd")},
                                   {0, QStringLiteral("*.usda")},
                                   {0, QStringLiteral("*.usdc")},
                                   {0, QStringLiteral("*.usdz")},
                                   {0, QStringLiteral("*.obj")},
                                   {0, QStringLiteral("*.GLB")},
                                   {0, QStringLiteral("*.GLTF")},
                                   {0, QStringLiteral("*.FBX")},
                                   {0, QStringLiteral("*.USD")},
                                   {0, QStringLiteral("*.USDA")},
                                   {0, QStringLiteral("*.USDC")},
                                   {0, QStringLiteral("*.USDZ")},
                                   {0, QStringLiteral("*.OBJ")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Import"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("multiple"), false);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(folder));
    options.insert(QStringLiteral("filters"),
                   QVariant::fromValue(PortalFileFilters{models, {tr("All files"), {{0, QStringLiteral("*")}}}}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(models));
    requestFile(QStringLiteral("OpenFile"), tr("Import a model"), options);
}

void PortalFilePicker::openEnvironmentImage(const QString &folder) {
    const PortalFileFilter images{tr("Panoramas"),
                                  {{0, QStringLiteral("*.hdr")}, {0, QStringLiteral("*.HDR")},
                                   {0, QStringLiteral("*.png")}, {0, QStringLiteral("*.PNG")},
                                   {0, QStringLiteral("*.jpg")}, {0, QStringLiteral("*.JPG")},
                                   {0, QStringLiteral("*.jpeg")}, {0, QStringLiteral("*.JPEG")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Use"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("multiple"), false);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(folder));
    options.insert(QStringLiteral("filters"),
                   QVariant::fromValue(PortalFileFilters{images, {tr("All files"), {{0, QStringLiteral("*")}}}}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(images));
    requestFile(QStringLiteral("OpenFile"), tr("Environment Image"), options);
}

void PortalFilePicker::openImage(const QString &folder) {
    const PortalFileFilter images{tr("Images"),
                                  {{0, QStringLiteral("*.png")}, {0, QStringLiteral("*.PNG")}, {0, QStringLiteral("*.jpg")},
                                   {0, QStringLiteral("*.JPG")}, {0, QStringLiteral("*.jpeg")}, {0, QStringLiteral("*.JPEG")},
                                   {0, QStringLiteral("*.webp")}, {0, QStringLiteral("*.bmp")}, {0, QStringLiteral("*.tga")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Choose"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("multiple"), false);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(folder));
    options.insert(QStringLiteral("filters"),
                   QVariant::fromValue(PortalFileFilters{images, {tr("All files"), {{0, QStringLiteral("*")}}}}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(images));
    requestFile(QStringLiteral("OpenFile"), tr("Choose an image"), options);
}

void PortalFilePicker::exportGltf(const QString &suggestedPath) {
    exportAs(suggestedPath, tr("glTF binary"), QStringLiteral("*.glb"), tr("Export glTF"));
}

void PortalFilePicker::exportStl(const QString &suggestedPath) {
    exportAs(suggestedPath, QStringLiteral("STL"), QStringLiteral("*.stl"), tr("Export STL"));
}

void PortalFilePicker::exportUsd(const QString &suggestedPath) {
    const QString pattern = suggestedPath.endsWith(u".usdz") ? QStringLiteral("*.usdz")
        : suggestedPath.endsWith(u".usdc")                   ? QStringLiteral("*.usdc")
                                                             : QStringLiteral("*.usda");
    exportAs(suggestedPath, QStringLiteral("USD"), pattern, tr("Export USD"));
}

void PortalFilePicker::exportAs(const QString &suggestedPath, const QString &kind, const QString &pattern,
                                const QString &title) {
    const QFileInfo target(suggestedPath);
    const PortalFileFilter filter{kind, {{0, pattern}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Export"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(PortalFileFilters{filter}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(filter));
    requestFile(QStringLiteral("SaveFile"), title, options);
}

void PortalFilePicker::saveRender(const QString &suggestedPath) {
    const QFileInfo target(suggestedPath);
    const PortalFileFilter png{tr("PNG image"), {{0, QStringLiteral("*.png")}}};
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Save"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(PortalFileFilters{png}));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(png));
    requestFile(QStringLiteral("SaveFile"), tr("Save Render"), options);
}

void PortalFilePicker::saveVideo(const QString &suggestedPath) {
    exportAs(suggestedPath, tr("MP4 video"), QStringLiteral("*.mp4"), tr("Save Video"));
}

bool PortalFilePicker::connectToRequestPath(const QString &path) {
    m_pendingPath = path;
    return QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
        QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
        this, SLOT(handleResponse(uint,QVariantMap)));
}

void PortalFilePicker::closePendingRequest() {
    if (m_pendingPath.isEmpty())
        return;
    // Send directly rather than through QDBusInterface, whose constructor
    // blocks on synchronous Introspect and could stall shutdown if the portal hung.
    QDBusConnection::sessionBus().send(QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
        QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Close")));
}

void PortalFilePicker::requestFile(const QString &method, const QString &title, QVariantMap options) {
    // A request whose Response never arrives (the portal crashed or was
    // killed with the dialog up) must not wedge every later dialog behind
    // it: close the stuck one best-effort and replace it.
    if (m_pending) {
        closePendingRequest();
        clearPending();
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    QDBusInterface portal(QStringLiteral("org.freedesktop.portal.Desktop"),
                          QStringLiteral("/org/freedesktop/portal/desktop"),
                          QStringLiteral("org.freedesktop.portal.FileChooser"),
                          bus);
    if (!portal.isValid()) {
        emit failed(QString());
        return;
    }

    // Subscribe to the Response signal at the request path the portal will
    // derive from our handle_token *before* making the call, so a response
    // can't slip past while our match rule is still being installed.
    const QString token = portalToken();
    options.insert(QStringLiteral("handle_token"), token);
    QString sender = bus.baseService().mid(1);
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    const QString predictedPath =
        QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);

    m_pending = true;
    if (!connectToRequestPath(predictedPath)) {
        clearPending();
        emit failed(bus.lastError().message());
        return;
    }

    const int generation = ++m_pendingGeneration;
    auto *watcher = new QDBusPendingCallWatcher(
        portal.asyncCall(method, QString(), title, options), this);
    m_pendingWatcher = watcher;

    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation]() {
        QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        watcher->deleteLater();
        if (m_pendingWatcher == watcher)
            m_pendingWatcher = nullptr;

        // Superseded by a newer request, or a response may already have
        // been handled while the reply was in flight.
        if (generation != m_pendingGeneration || !m_pending)
            return;

        if (reply.isError()) {
            clearPending();
            emit failed(reply.error().message());
            return;
        }

        // Old portal versions can hand back a different request path than the
        // handle_token predicts; move our subscription over if so.
        const QString actualPath = reply.value().path();
        if (actualPath != m_pendingPath) {
            QDBusConnection::sessionBus().disconnect(
                QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
                QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
                this, SLOT(handleResponse(uint,QVariantMap)));
            if (!connectToRequestPath(actualPath)) {
                clearPending();
                emit failed(QDBusConnection::sessionBus().lastError().message());
            }
        }
    });
}

void PortalFilePicker::handleResponse(uint response, const QVariantMap &results) {
    clearPending();

    // 1 is the user dismissing the dialog, 2 the dialog ending some other way;
    // neither chose a file.
    const QStringList uris = results.value(QStringLiteral("uris")).toStringList();
    if (response != 0 || uris.isEmpty()) {
        emit canceled();
        return;
    }
    emit chosen(QUrl(uris.first()));
}

void PortalFilePicker::clearPending() {
    // A caller that never gets its reply must not outlive the request it
    // belonged to (repeated stuck requests would otherwise pile them up).
    if (m_pendingWatcher) {
        m_pendingWatcher->deleteLater();
        m_pendingWatcher = nullptr;
    }
    if (!m_pendingPath.isEmpty()) {
        QDBusConnection::sessionBus().disconnect(
            QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
            QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
            this, SLOT(handleResponse(uint,QVariantMap)));
    }

    m_pendingPath.clear();
    m_pending = false;
}
