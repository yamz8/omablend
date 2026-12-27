#include "recovery.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QThread>
#include <QUuid>
#include <utility>

#include "backend.h"
#include "jsontext.h"
#include "scenefile.h"

namespace {
QString lockOf(const QString &copy) { return copy + ".lock"; }

// A copy's fields, "scene" empty, and the scene it holds.
struct Copy {
    QJsonObject fields;
    QByteArray scene;
};

Copy readCopy(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QByteArray json = file.readAll();
    Copy copy;
    const bool taken = takeText(&json, "scene", &copy.scene);
    copy.fields = QJsonDocument::fromJson(json).object();
    if (!taken)
        copy.scene = copy.fields.value("scene").toString().toUtf8();
    return copy;
}

// Whether the window that wrote the copy is gone.
bool leftBehind(const QString &copy) {
    QLockFile lock(lockOf(copy));
    lock.setStaleLockTime(0);
    return lock.tryLock(0);
}
} // namespace

QString Recovery::defaultFolder() {
    const QString state = qEnvironmentVariable("XDG_STATE_HOME");
    return (state.isEmpty() ? QDir::homePath() + "/.local/state" : state) + "/omablend/recovery";
}

Recovery::Recovery(Backend *backend, const QString &folder, int delay, QObject *parent)
    : QObject(parent), m_backend(backend), m_folder(folder) {
    m_timer.setSingleShot(true);
    m_timer.setInterval(delay);
    connect(&m_timer, &QTimer::timeout, this, &Recovery::write);
    connect(m_backend, &Backend::sceneTouched, this, &Recovery::changed);
    connect(m_backend, &Backend::dirtyChanged, this, &Recovery::changed);
}

Recovery::~Recovery() {
    if (m_writing) {
        m_writing->disconnect(this);
        m_writing->wait();
    }
    remove();
}

void Recovery::changed() {
    if (m_backend->dirty()) {
        m_timer.start();
        return;
    }
    m_timer.stop();
    if (!m_writing)
        remove();
}

void Recovery::write() {
    if (!m_backend->dirty())
        return;
    // One at a time, and never half a drag: what is shown then isn't work
    // done yet.
    if (m_writing || m_backend->dragging()) {
        m_timer.start();
        return;
    }
    if (!m_lock) {
        if (!QDir().mkpath(m_folder))
            return;
        // Someone's work, for them alone.
        QFile::setPermissions(m_folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        m_copy = m_folder + '/' + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json";
        m_lock = std::make_unique<QLockFile>(lockOf(m_copy));
        m_lock->setStaleLockTime(0);
        if (!m_lock->tryLock(0)) {
            m_lock.reset();
            return;
        }
    }
    // Turning a large scene into text takes a while, so it is done on a
    // thread of its own, from copies that share the scene's data.
    QJsonObject copy{{"file", m_backend->filePath()},
                     {"disk", QString::fromLatin1(m_backend->diskHash().toHex())},
                     {"when", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    m_writing = QThread::create([copy, path = m_copy, objects = m_backend->storedObjects(), render = m_backend->renderSettings(),
                                 timing = m_backend->timing(), extra = m_backend->extraFields(), collections = m_backend->collections(),
                                 rules = m_backend->rules()]() mutable {
        // Image paths stay absolute, as this isn't the scene's folder.
        copy.insert("scene", "");
        const AroundText around(copy, "scene");
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        if (file.open(QIODevice::WriteOnly)) {
            const auto write = [&](QByteArrayView piece) { return file.write(piece.data(), piece.size()) == piece.size(); };
            const auto quote = [&](QByteArrayView piece) { return write(quotedText(piece)); };
            if (write(around.before) && sendSceneJson(quote, objects, render, timing, {}, extra, collections, rules) && write(around.after))
                file.commit();
        }
    });
    connect(m_writing, &QThread::finished, this, &Recovery::written);
    connect(m_writing, &QThread::finished, m_writing, &QObject::deleteLater);
    m_writing->start(QThread::LowPriority);
}

void Recovery::written() {
    m_writing.clear();
    // Saved, or discarded, while the copy was being written.
    if (!m_backend->dirty())
        remove();
    if (m_older) {
        m_older = false;
        write();
    }
    if (m_writing)
        return;
    const QList<std::function<void()>> asked = std::exchange(m_asked, {});
    for (const auto &then : asked)
        then();
}

void Recovery::keepNow(const std::function<void()> &then) {
    m_asked << then;
    if (m_writing) {
        m_older = true;
        return;
    }
    m_timer.stop();
    write();
    // Nothing unsaved, or nowhere to write it.
    if (!m_writing)
        for (const auto &one : std::exchange(m_asked, {}))
            one();
}

void Recovery::remove() {
    if (!m_lock)
        return;
    QFile::remove(m_copy);
    m_lock.reset();
    m_copy.clear();
}

Recovery::Found Recovery::find(const QString &scenePath) const {
    const QString wanted = scenePath.isEmpty() ? QString() : QFileInfo(scenePath).absoluteFilePath();
    Found found;
    for (const QFileInfo &info : QDir(m_folder).entryInfoList({"*.json"}, QDir::Files)) {
        const QString path = info.absoluteFilePath();
        if (path == m_copy || !leftBehind(path))
            continue;
        const QJsonObject copy = readCopy(path).fields;
        const QDateTime when = QDateTime::fromString(copy.value("when").toString(), Qt::ISODateWithMs);
        const QString file = copy.value("file").toString();
        if (!copy.value("scene").isString() || !when.isValid() || (!wanted.isEmpty() && file != wanted))
            continue;
        if (found.copy.isEmpty() || when > found.when)
            found = {path, file, when};
    }
    return found;
}

bool Recovery::restore(const Found &found) {
    const Copy copy = readCopy(found.copy);
    if (!m_backend->recover(copy.scene, found.file, QByteArray::fromHex(copy.fields.value("disk").toString().toLatin1())))
        return false;
    // The old copy stays until this window has one of its own.
    m_timer.stop();
    write();
    if (m_writing)
        m_writing->wait();
    if (QFile::exists(m_copy) || !m_backend->dirty())
        discard(found);
    return true;
}

void Recovery::discard(const Found &found) {
    if (!found.copy.isEmpty())
        QFile::remove(found.copy);
}

void Recovery::offer(QObject *window, const QString &scenePath) {
    m_offered = find(scenePath);
    QObject *dialog = window ? window->findChild<QObject *>("recoveryDialog") : nullptr;
    if (m_offered.copy.isEmpty() || !dialog)
        return;
    dialog->setProperty("fileName", QFileInfo(m_offered.file).fileName());
    dialog->setProperty("when", m_offered.when.toLocalTime());
    connect(dialog, SIGNAL(restoreChosen()), this, SLOT(restoreChosen()), Qt::UniqueConnection);
    connect(dialog, SIGNAL(discardChosen()), this, SLOT(discardChosen()), Qt::UniqueConnection);
    QMetaObject::invokeMethod(dialog, "open");
}

void Recovery::restoreChosen() { restore(m_offered); }
void Recovery::discardChosen() { discard(m_offered); }
