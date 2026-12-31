#pragma once

// Adapted from Omacut's src/filepicker.h (https://github.com/omacom/omacut,
// MIT License, Copyright (c) 2026 David Heinemeier Hansson): the desktop's
// file dialog behind an interface, so tests can answer in its place.

#include <QObject>
#include <QString>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    // Each asks once and answers later with exactly one of the signals below.
    // A new request replaces one still waiting, which then never answers.
    virtual void openScene(const QString &folder) = 0;
    virtual void saveScene(const QString &suggestedPath) = 0;
    virtual void exportObj(const QString &suggestedPath) = 0;
    virtual void importModel(const QString &folder) = 0;
    virtual void exportGltf(const QString &suggestedPath) = 0;
    virtual void exportStl(const QString &suggestedPath) = 0;
    // USD, a .usda, a .usdc or a .usdz as the path suggested ends. A picker that can't ask answers that there is no dialog.
    virtual void exportUsd(const QString &suggestedPath) {
        Q_UNUSED(suggestedPath);
        emit failed(QString());
    }
    // Where to save a rendered image, as PNG. A picker that can't ask
    // answers that there is no dialog.
    virtual void saveRender(const QString &suggestedPath) {
        Q_UNUSED(suggestedPath);
        emit failed(QString());
    }
    // A panorama to light the scene with (.hdr, .png or .jpg); the same
    // default.
    virtual void openEnvironmentImage(const QString &folder) {
        Q_UNUSED(folder);
        emit failed(QString());
    }
    // Where to save a rendered animation, as MP4; the same default.
    virtual void saveVideo(const QString &suggestedPath) {
        Q_UNUSED(suggestedPath);
        emit failed(QString());
    }

    // An image to put on a surface (PNG, JPEG and the other formats Qt
    // reads); the same default.
    virtual void openImage(const QString &folder) {
        Q_UNUSED(folder);
        emit failed(QString());
    }

signals:
    void chosen(const QUrl &url);
    // The user dismissed the dialog.
    void canceled();
    // The dialog couldn't be shown or didn't answer properly. The detail is
    // the system's own words, and empty when there is no file dialog at all.
    void failed(const QString &detail);
};
