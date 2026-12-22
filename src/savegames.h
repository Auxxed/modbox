#pragma once

#include <QCoreApplication>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "models.h"

// A folder a game keeps its saved games in.
struct SaveFolder {
    QString key;      // How a copy finds it again: "saves", "cloud", "cloud-2"
    QString label;    // How the window names it: "Saves", "Steam Cloud"
    QString path;     // Where it is now
    QStringList skip; // Names in it that are no saves, such as logs or the mods of Balatro: wildcards
};

// One copy of a game's saves.
struct SaveBackup {
    QString id;     // Its folder: "20261217-184500"
    QDateTime when;
    QString pack;   // The pack that was on, "" for none
    QString reason; // "play", "hand", "restore"
    int files = 0;
    qint64 bytes = 0;
    QVariantMap toVariantMap() const;
};

// Copies of a game's saves, made before the game starts, so that a mod that breaks a save costs
// nothing. Files that didn't change since the copy before are hard links to it, so a copy of
// saves that didn't change takes no room; and no copy at all is made then.
class SaveGames {
    Q_DECLARE_TR_FUNCTIONS(SaveGames)

public:
    explicit SaveGames(const QString &root); // The folder for every game's copies

    // Where this game keeps its saves, as far as Modbox knows: only folders that are there.
    static QList<SaveFolder> locate(const GameEntry &game, const QString &steamRoot);

    enum class Result { Made, Unchanged, NothingFound, Failed };
    // The copy called spare stays, however old it is.
    Result backUp(const GameEntry &game, const QString &steamRoot, const QString &reason, const QString &pack,
                  SaveBackup *made = nullptr, QString *error = nullptr, const QString &spare = {}) const;
    QList<SaveBackup> list(const QString &gameId) const; // Newest first
    // Puts the saves back as they were in that copy. What is there now is copied first, so this
    // can be undone in turn.
    bool restore(const GameEntry &game, const QString &steamRoot, const QString &id, const QString &pack, QString *error = nullptr) const;
    QString folder(const QString &gameId) const;

    // Copies kept, plus the newest one of every pack. As many made by hand are kept besides.
    static constexpr int kKeep = 25;
    static constexpr qint64 kMaxNewBytes = 4LL * 1024 * 1024 * 1024; // What one copy may add

private:
    QString m_root;
    void prune(const QString &gameId, const QString &spare) const;
};
