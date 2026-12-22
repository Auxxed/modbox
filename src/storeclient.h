#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <functional>
#include <QSet>
#include <QString>
#include <QVariantList>

#include "gamediscovery.h"
#include "models.h"

// A tool Modbox installs from its makers' own releases on GitHub, and keeps up to date from there.
struct GithubTool {
    QString id;      // the mod's id, the same as for its file added by hand
    QString name;
    QString owner;
    QString repo;    // "wopss/RED4ext"
    QString asset;   // which file of a release it is
    QString version; // the one Modbox was tried with, for when GitHub can't be asked
    QString url;
};

struct ThunderstoreCommunity {
    QString identifier;
    QString name;

    QVariantMap toVariantMap() const {
        return {{"identifier", identifier}, {"name", name}};
    }
};

class QThread;

class StoreClient : public QObject {
    Q_OBJECT

public:
    ~StoreClient() override;
    explicit StoreClient(const QString &cacheRoot = {}, QObject *parent = nullptr);

    // Parse raw Thunderstore v1 package array JSON into sorted StorePackage entries.
    static QList<StorePackage> parseThunderstoreCatalog(const QByteArray &jsonBytes);
    static QByteArray thunderstoreJson(const QList<StorePackage> &catalog);

    // Parse Thunderstore /api/experimental/community/ page JSON.
    static QList<ThunderstoreCommunity> parseThunderstoreCommunities(const QByteArray &jsonBytes,
                                                                     QString *nextLinkOut = nullptr);

    // Parse a Nexus search answer. Mods marked as adult are left out.
    static QList<StorePackage> parseNexusGraphQLCatalog(const QByteArray &jsonBytes, const QString &domain);

    // Given a catalog and a target package fullName (e.g. "Author-Mod"), resolve the
    // full dependency chain in install order (dependencies first, target last).
    static QList<StorePackage> resolveDependencies(const QList<StorePackage> &catalog,
                                                   const QString &targetFullName);

    // Which mod loader a package is: "bepinex", "melonloader", "lovely", "steamodded", "ue4ss", a
    // loader Modbox cannot install yet ("gdweave", "northstar", "umm"...), or "" for a mod.
    static QString loaderFamily(const QString &fullName);
    // Also knows a loader that was added by hand, by the files it brings.
    static QString loaderFamily(const ModEntry &mod);
    static bool isSupportedLoader(const QString &family);

    // The loader packages mods in this community are built on, dependencies first. Picks one
    // loader by how many mods depend on it; empty when the community needs none.
    static QList<StorePackage> detectCoreLoaderPackages(const QList<StorePackage> &catalog);

    // The loader build for a Unity game whose catalog names none. An empty fullName means no
    // build fits.
    static StorePackage bepInExFor(const UnityBuild &build);
    static StorePackage melonLoaderFor(const UnityBuild &build);
    static StorePackage gdWeavePackage();
    static StorePackage smapiPackage();
    static const QList<GithubTool> &githubTools();
    static const GithubTool *githubTool(const QString &modId);
    static QList<GithubTool> cyberpunkTools(); // what nearly every mod for Cyberpunk 2077 needs
    // The package of a tool: the version Modbox knows, or the newest from GitHub's answer for
    // /releases/latest. An empty fullName means the answer has nothing that fits.
    static StorePackage githubPackage(const GithubTool &tool);
    static StorePackage githubPackage(const GithubTool &tool, const QByteArray &latestRelease, const QString &web = QStringLiteral("https://github.com"));

    // Swaps packages that only work inside other mod managers, only in 64-bit games or only in
    // Windows games for the real thing.
    static StorePackage installable(const StorePackage &pkg, const UnityBuild &build = {});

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
    // Mods of a game on Nexus, also without a key. A new search replaces one that is still running.
    void fetchNexusCatalog(const QString &nexusDomain, const QString &query, const QString &sortBy);
    void setNexusUrl(const QString &url) { m_nexusUrl = url; }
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
    // Reads a catalog on a thread of its own, since the biggest take seconds, and then says it is
    // ready. saveTo is where the short version goes, or empty.
    void readCatalog(const QString &slug, const std::function<QByteArray()> &json, const QString &saveTo);

    QString m_cacheRoot;
    QNetworkAccessManager m_nam;
    QString m_nexusUrl = QStringLiteral("https://api.nexusmods.com");
    QPointer<QNetworkReply> m_nexusReply;
    QSet<QThread *> m_readers;
};
