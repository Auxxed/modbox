#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// What is known about mods for Stardew Valley, and about SMAPI, the program that loads them.

struct SmapiMod {
    QString folder; // Where its manifest.json is, or "" for the top of the download
    QString id, name, author, version, description;
    QString packFor;   // The mod that reads this one, if it has no code of its own
    QStringList needs; // Ids of mods that must be there, packFor included
};

// SMAPI takes JSON with comments and with a comma after the last item, and mods have both.
QJsonObject readRelaxedJson(QByteArray text);

QList<SmapiMod> smapiModsIn(const QString &folder);

// Where the files of a mod go: staged path -> path in the game.
QHash<QString, QString> placeStardewFiles(const QStringList &files, const QList<SmapiMod> &mods, const QString &modId);

// SMAPI is there if one of these files is.
bool isSmapi(const QStringList &files);
// The part of SMAPI's installer that holds what goes into the game, or "" if this isn't the installer.
QString smapiPayload(const QString &folder);
// Does to the unpacked payload what the installer does to the game.
bool prepareSmapi(const QString &folder);
// SMAPI loads the game's own libraries by a list that has to be the game's. Updates change it.
bool followGame(const QString &gameFolder, const QString &smapiFolder);
// SMAPI put there by hand.
bool hasSmapi(const QString &gameFolder);
bool isLinuxStardew(const QString &gameFolder);
// SMAPI looks for the game next to itself, and a link would lead it to Modbox's folder.
bool mustBeCopied(const QString &gamePath);
