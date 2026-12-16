#pragma once

#include <QList>
#include <QString>

#include "models.h"

struct DiscoveryPaths {
    QString steamRoot;
    QString omakadeDb;
    QString heroicInstalledJson;
    QString lutrisDb;
    QString customGamesJson;

    static DiscoveryPaths defaults();
};

struct UnityBuild {
    bool isUnity = false;
    bool il2cpp = false;
    bool is32Bit = false;
    bool nativeLinux = false;
    QString executableName;
};

class GameDiscovery {
public:
    static QList<GameEntry> discoverAll(const DiscoveryPaths &paths = DiscoveryPaths::defaults());

    // Individual source scanners (exposed for unit tests with temp directories).
    static QList<GameEntry> scanSteam(const QString &steamRoot);
    static QList<GameEntry> scanOmakade(const QString &dbPath, const QString &steamRoot = {});
    static QList<GameEntry> scanHeroic(const QString &installedJsonPath);
    static QList<GameEntry> scanLutris(const QString &dbPath);
    static QList<GameEntry> loadCustomGames(const QString &customGamesJson);
    static bool saveCustomGames(const QString &customGamesJson, const QList<GameEntry> &games);

    // Inspect a game directory to infer engine/loader type and storefront slugs.
    static QString detectLoaderType(const QString &installPath, const QString &title = {});
    static void enrichMetadata(GameEntry *game);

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
