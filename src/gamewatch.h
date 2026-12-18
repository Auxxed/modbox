#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

#include "models.h"

// Notices when a game Modbox started is running and when it is gone again, from the processes on
// the PC: Steam starts it, not Modbox. A game that closes again within a minute has likely crashed.
class GameWatch : public QObject {
    Q_OBJECT

public:
    explicit GameWatch(QObject *parent = nullptr);

    void watch(const GameEntry &game, bool modded);
    void stop();
    QString gameId() const { return m_game.id; }
    bool running() const { return m_running; }
    // Whether a process with these arguments is this game, or Steam's own process that waits for it.
    static bool isGameProcess(const QStringList &args, const GameEntry &game);
    static bool anyRunning(const GameEntry &game, const QString &proc = QStringLiteral("/proc"));

    // What the loader's log says about a crash since then: {log, line, blamedId, blamedName}, or empty.
    static QVariantMap crashHints(const GameEntry &game, const QList<ModEntry> &mods, const QDateTime &since);
    // The same, from the text of a log.
    static QVariantMap blame(const QString &logText, const QList<ModEntry> &mods);

    static constexpr int kQuickSeconds = 60;   // A game that closes sooner likely crashed
    static constexpr int kWaitSeconds = 240;   // How long Steam may take to start it

signals:
    void started(const QString &gameId);
    void ended(const QString &gameId, int seconds, bool modded, const QDateTime &since);

private:
    void poll();
    QTimer m_timer;
    GameEntry m_game;
    bool m_modded = false;
    bool m_running = false;
    QElapsedTimer m_since; // Since it was asked to start, then since it started
    QDateTime m_startedAt;
};
