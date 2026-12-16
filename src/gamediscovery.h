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
    static QString makeGameId(const QString &source, const QString &rawKey);

    // Parses Steam VDF/ACF files into a flat key->value or library list.
    static QStringList parseSteamLibraryPaths(const QString &vdfPath, const QString &defaultSteamRoot);
    static bool isRuntimeOrToolApp(const QString &appId, const QString &name);
};
