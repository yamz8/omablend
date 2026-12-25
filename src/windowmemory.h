#pragma once

#include <QObject>

// What the window keeps from one time to the next that is no scene's: whether
// the toolbar shows, and how high the recipe board is. In a small file in the
// state folder, once main() has said where; without that, as in the tests, it
// is only remembered while it lasts.
class WindowMemory : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool toolbar READ toolbar WRITE setToolbar NOTIFY changed)
    // In logical pixels, or 0 for as high as it comes by itself.
    Q_PROPERTY(int boardHeight READ boardHeight WRITE setBoardHeight NOTIFY changed)

public:
    explicit WindowMemory(QObject *parent = nullptr);

    // $XDG_STATE_HOME/omablend/window.json.
    static QString defaultFile();
    // Where those made from here on read and write; empty for nowhere.
    static void keepIn(const QString &file);

    bool toolbar() const { return m_toolbar; }
    void setToolbar(bool shown);
    int boardHeight() const { return m_boardHeight; }
    void setBoardHeight(int height);

signals:
    void changed();

private:
    void keep();

    const QString m_file;
    bool m_toolbar = true;
    int m_boardHeight = 0;
};
