#pragma once

#include <QString>
#include <QStringList>

// What is known about the files of mods for Oblivion, Fallout, Skyrim and Starfield.

// The other plugins that a .esp, .esm or .esl needs, as it names them itself. The game stops at the
// start when one of them isn't there.
QStringList pluginMasters(const QString &path);

// These three take a name in lower case.
bool isPluginFile(const QString &name);
bool isDataFile(const QString &name);   // Read by the game only when it is directly in its Data folder
bool isDataFolder(const QString &name); // A folder in there that the game or a well-known tool reads

// Some downloads hold several mods in folders of their own, such as "00 Core" and "01 Bigger textures",
// and leave it to the player to copy the right ones. Gives those folders, or none for a mod that is one whole.
QStringList modParts(const QStringList &files);
