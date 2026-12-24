#pragma once

// Adapted from Omacut's src/portalfilepicker.h (https://github.com/omacom/omacut,
// MIT License, Copyright (c) 2026 David Heinemeier Hansson).

#include <QVariantMap>

#include "filepicker.h"

class QDBusPendingCallWatcher;

// The file dialog through xdg-desktop-portal's FileChooser, so it is always
// the desktop's own dialog, never Qt's fallback.
class PortalFilePicker : public FilePicker {
    Q_OBJECT

public:
    explicit PortalFilePicker(QObject *parent = nullptr);
    ~PortalFilePicker() override;

    void openScene(const QString &folder) override;
    void saveScene(const QString &suggestedPath) override;
    void exportObj(const QString &suggestedPath) override;
    void importModel(const QString &folder) override;
    void exportGltf(const QString &suggestedPath) override;
    void exportStl(const QString &suggestedPath) override;
    void exportUsd(const QString &suggestedPath) override;
    void saveRender(const QString &suggestedPath) override;
    void saveVideo(const QString &suggestedPath) override;
    void openEnvironmentImage(const QString &folder) override;
    void openImage(const QString &folder) override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    void requestFile(const QString &method, const QString &title, QVariantMap options);
    void exportAs(const QString &suggestedPath, const QString &kind, const QString &pattern, const QString &title);
    bool connectToRequestPath(const QString &path);
    void clearPending();
    // Best-effort Close of the pending portal request, if there is one.
    void closePendingRequest();

    QString m_pendingPath;
    bool m_pending = false;
    // Bumped per request, so a late reply for a replaced request is ignored.
    int m_pendingGeneration = 0;
    QDBusPendingCallWatcher *m_pendingWatcher = nullptr;
};
