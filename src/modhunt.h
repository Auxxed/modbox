#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "models.h"

// Finds the one mod that breaks a game by halving: half of the mods that may be it are on, the
// player tries the game and says whether it is still broken, and the half it is in is halved again.
// Eleven mods take four tries.
//
// The mods are tried in an order where everything a mod needs comes before it, and loaders before
// everything, so every test has what its mods need: the first half of that order is on, along
// with every mod that was on in a test that went well. Mods out of the running stay off.
struct ModHunt {
    QString gameId;
    QString profile;
    QStringList original; // What was on when it started, to put back afterwards
    QStringList suspects; // One of these breaks the game, in the order they are tried
    QStringList cleared;  // On in a test that went well
    QStringList testing;  // On in the test now, with the cleared ones
    int step = 0;         // Tests answered
    int total = 0;        // Suspects at the start

    bool running() const { return !gameId.isEmpty(); }
    QString found() const { return suspects.size() == 1 ? suspects.first() : QString(); }
    QStringList onNow() const { return cleared + testing; }
    int testsLeft() const; // At most

    // Needs two mods that are on, or returns an empty hunt.
    static ModHunt start(const QString &gameId, const ProfileEntry &pack);
    // Drops what is no longer in the pack. False when the hunt can't go on.
    bool fit(const ProfileEntry &pack);
    void answer(bool stillBroken);

    // Mods others are built on: loaders, and the tools Modbox gets from GitHub.
    static bool isBase(const ModEntry &mod);

    QJsonObject toJson() const;
    static ModHunt fromJson(const QJsonObject &obj);

private:
    void plan();
};
