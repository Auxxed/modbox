#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QVariantList>

#include "gamediscovery.h"
#include "models.h"

struct ThunderstoreCommunity {
    QString identifier;
    QString name;

    QVariantMap toVariantMap() const {
        return {{"identifier", identifier}, {"name", name}};
    }
};

class StoreClient : public QObject {
    Q_OBJECT

public:
    explicit StoreClient(const QString &cacheRoot = {}, QObject *parent = nullptr);

    // Parse raw Thunderstore v1 package array JSON into sorted StorePackage entries.
    static QList<StorePackage> parseThunderstoreCatalog(const QByteArray &jsonBytes);

    // Parse Thunderstore /api/experimental/community/ page JSON.
    static QList<ThunderstoreCommunity> parseThunderstoreCommunities(const QByteArray &jsonBytes,
                                                                     QString *nextLinkOut = nullptr);

    // Parse Nexus v1 mod array JSON and Nexus v2 GraphQL response into StorePackage entries.
    static QList<StorePackage> parseNexusCatalog(const QByteArray &jsonBytes, const QString &domain);
    static QList<StorePackage> parseNexusGraphQLCatalog(const QByteArray &jsonBytes, const QString &domain);

    // Given a catalog and a target package fullName (e.g. "Author-Mod"), resolve the
    // full dependency chain in install order (dependencies first, target last).
    static QList<StorePackage> resolveDependencies(const QList<StorePackage> &catalog,
                                                   const QString &targetFullName);

    // Which mod loader a package is: "bepinex", "lovely", "steamodded", "ue4ss", a loader Modbox
    // cannot install yet ("melonloader", "gdweave", "northstar", "hell2modding"), or "" for a mod.
    static QString loaderFamily(const QString &fullName);
    static bool isSupportedLoader(const QString &family);

    // The loader packages mods in this community are built on, dependencies first. Picks one
    // loader by how many mods depend on it; empty when the community needs none.
    static QList<StorePackage> detectCoreLoaderPackages(const QList<StorePackage> &catalog);

    // The official BepInEx build for a Unity game outside Thunderstore. An empty fullName means
    // no build fits.
    static StorePackage bepInExFor(const UnityBuild &build);

    // Swaps packages that only work inside other mod managers for the real thing.
    static StorePackage installable(const StorePackage &pkg);

    // Parse "Namespace-Name-1.2.3" dependency string into "Namespace-Name".
    static QString stripVersionFromDepString(const QString &depString);

    // Friendly classification of HTTP errors so 503 ("No cache available") never shows raw server errors.
    static bool isUnavailableCommunityError(int httpStatus, const QByteArray &body);

    // Filter & sort a catalog in memory (hides mod-manager self-packages like r2modman/Gale by default).
    static QList<StorePackage> filterAndSort(const QList<StorePackage> &catalog,
                                             const QString &query,
                                             const QString &sortBy,
                                             bool hideDeprecated = true,
                                             bool hideModManagers = true);

    void fetchThunderstoreCommunities(bool forceRefresh = false);
    void fetchThunderstoreCatalog(const QString &communitySlug, bool forceRefresh = false);
    void fetchNexusCatalog(const QString &nexusDomain,
                           const QString &searchQuery = {},
                           const QString &sortBy = QStringLiteral("downloads"),
                           const QString &apiKey = {});
    void fetchNexusTrending(const QString &nexusDomain, const QString &apiKey);
    void downloadToFile(const QString &url, const QString &destPath, const QVariantMap &context = {});

signals:
    void communitiesReady(const QList<ThunderstoreCommunity> &communities);
    void catalogReady(const QString &source, const QString &community, const QList<StorePackage> &packages);
    void catalogUnavailable(const QString &source, const QString &community, const QString &reason);
    void catalogError(const QString &source, const QString &community, const QString &message);
    void downloadFinished(const QString &destPath, const QVariantMap &context);
    void downloadError(const QString &url, const QString &message, const QVariantMap &context);

private:
    void fetchCommunitiesPage(const QUrl &url, QList<ThunderstoreCommunity> accumulated, int pagesLeft);

    QString m_cacheRoot;
    QNetworkAccessManager m_nam;
};
