#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

// What is known about mods for Baldur's Gate 3: .pak files, and the game's own list of the ones that are on.

struct Bg3Mod {
    QString id; // A UUID in lower case. Empty if the game loads the file without an entry in the list.
    QString name, folder, md5, version, handle;
    QHash<QString, QString> needs; // Id -> name of other mods that must be there. The game's own parts are left out.
};

// Reads the meta.lsx in a .pak. Gives a mod without an id when there is none, or when the file only
// replaces parts of the game.
Bg3Mod readBg3Pak(const QString &path);
Bg3Mod readBg3Meta(const QByteArray &xml);

// Undoes LZ4. Gives nothing if the data is damaged or doesn't have that size.
QByteArray unpackLz4(const QByteArray &data, qsizetype size);

// modsettings.lsx. Everything in it that isn't about these mods stays as it is, to the byte.
QByteArray emptyBg3List(); // With only the game itself in it, as the game writes it
QStringList bg3ListIds(const QByteArray &list, bool *readable);
QByteArray addToBg3List(const QByteArray &list, const QList<Bg3Mod> &mods);
QByteArray removeFromBg3List(const QByteArray &list, const QStringList &ids);
