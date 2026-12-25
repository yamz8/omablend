#include "windowmemory.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace {
QString s_file;
}

QString WindowMemory::defaultFile() {
    const QString state = qEnvironmentVariable("XDG_STATE_HOME");
    return (state.isEmpty() ? QDir::homePath() + "/.local/state" : state) + "/omablend/window.json";
}

void WindowMemory::keepIn(const QString &file) { s_file = file; }

WindowMemory::WindowMemory(QObject *parent) : QObject(parent), m_file(s_file) {
    QFile file(m_file);
    if (m_file.isEmpty() || !file.open(QIODevice::ReadOnly))
        return;
    // One that can't be read is as none: it holds nothing worth a word.
    const QJsonObject kept = QJsonDocument::fromJson(file.readAll()).object();
    m_toolbar = kept.value("toolbar").toBool(true);
    m_boardHeight = qBound(0, kept.value("boardHeight").toInt(), 10000);
}

void WindowMemory::setToolbar(bool shown) {
    if (shown == m_toolbar)
        return;
    m_toolbar = shown;
    keep();
}

void WindowMemory::setBoardHeight(int height) {
    height = qBound(0, height, 10000);
    if (height == m_boardHeight)
        return;
    m_boardHeight = height;
    keep();
}

void WindowMemory::keep() {
    emit changed();
    if (m_file.isEmpty())
        return;
    QDir().mkpath(QFileInfo(m_file).path());
    QSaveFile file(m_file);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(QJsonObject{{"toolbar", m_toolbar}, {"boardHeight", m_boardHeight}}).toJson());
        file.commit();
    }
}
