#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QList>
#include <QString>

#include "models.h"

struct DiscoveryPaths {
    QString steamRoot;
    QString omakadeDb;
    QString heroicInstalledJson;
    QString epicInstallations; // Epic's own launcher for Linux
    QString lutrisDb;
    QString customGamesJson;

    static DiscoveryPaths defaults();
};

struct UnityBuild {
    bool isUnity = false;
    bool il2cpp = false;
    bool is32Bit = false;
    bool nativeLinux = false;
    QString executable; // In the game's folder
};

class GameDiscovery {
    Q_DECLARE_TR_FUNCTIONS(GameDiscovery)
public:
    static QList<GameEntry> discoverAll(const DiscoveryPaths &paths = DiscoveryPaths::defaults());

    // Individual source scanners (exposed for unit tests with temp directories).
    static QList<GameEntry> scanSteam(const QString &steamRoot);
    static QList<GameEntry> scanOmakade(const QString &dbPath, const QString &steamRoot = {});
    static QList<GameEntry> scanHeroic(const QString &installedJsonPath);
    static QList<GameEntry> scanEpic(const QString &installationsPath);
    static QList<GameEntry> scanLutris(const QString &dbPath, const QString &home = QDir::homePath());
    // A shell command that asks Lutris to start this game, or "" when slug (or the Flatpak id)
    // is not a single token. The command is run with sh -c, so anything else would be more commands.
    static QString lutrisLaunchCommand(const QString &flatpakId, const QString &slug);
    static QList<GameEntry> loadCustomGames(const QString &customGamesJson);
    // False when the file is there and damaged, so saving would lose the games in it.
    static bool canReadCustomGames(const QString &customGamesJson, QString *error);
    static bool saveCustomGames(const QString &customGamesJson, const QList<GameEntry> &games);

    // Inspect a game directory to infer engine/loader type and storefront slugs.
    static QString detectLoaderType(const QString &installPath, const QString &title = {});
    // keepFolder: installPath is known to be the game's own folder, so don't look for a better one.
    static void enrichMetadata(GameEntry *game, bool keepFolder = false);
    // A mod loader this game's mods need and Modbox can't install, or "".
    static QString missingLoaderFor(const GameEntry &game);
    // The Flatpak app a launcher's file or folder belongs to, such as "com.valvesoftware.Steam".
    static QString flatpakOf(const QString &path);
    // Whether the user let that app see a folder, with `flatpak override` or Flatseal.
    static bool flatpakMaySee(const QString &app, const QString &folder, const QString &home = QDir::homePath());

    // Thunderstore's own data, bundled by bin/update-games. The loader a community's mods are
    // built on ("bepinex", "melonloader", "recursive-melonloader"...), "" when unknown.
    static QString communityLoader(const QString &slug);
    // The loader type to use for a game linked to a community. Its files show that it is made in
    // Unity, but not which of Unity's two loaders the mods there are built on.
    static QString loaderTypeFor(const QString &detected, const QString &slug);
    // For communities on MelonLoader before 0.7: the folder each file extension goes to, with ""
    // for everything else. Empty for the others.
    static QHash<QString, QString> communityRoutes(const QString &slug);
    // The loader a package such as "LavaGang-MelonLoader" is, "" for anything else.
    static QString packageLoader(const QString &fullName);

    // Whether the folder ships EasyAntiCheat, BattlEye or the like.
    static bool hasAntiCheatFiles(const QString &gameRoot);

    // The Wine prefix Lutris runs a game in when its settings name none: the closest one above
    // the exe, else the shared default of the Proton or Wine version it uses. "" when that
    // prefix doesn't exist yet.
    static QString lutrisDefaultPrefix(const QString &exePath, const QString &wineVersion, const QString &home);

    // Some installs keep the game one or two folders below the install directory
    // (PlateUp/PlateUp, "<title>-Repack/<title>"). Returns the folder the game runs from.
    static QString resolveGameRoot(const QString &installPath);

    // Which BepInEx build a Unity game needs, read from its files and executable header.
    static UnityBuild inspectUnity(const QString &gameRoot);
    static QString makeGameId(const QString &source, const QString &rawKey);

    // Parses Steam VDF/ACF files into a flat key->value or library list.
    static QStringList parseSteamLibraryPaths(const QString &vdfPath, const QString &defaultSteamRoot);
    static bool isRuntimeOrToolApp(const QString &appId, const QString &name);
};
