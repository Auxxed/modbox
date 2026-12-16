#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>

#include "models.h"

class StoreClient : public QObject {
    Q_OBJECT

public:
    explicit StoreClient(const QString &cacheRoot = {}, QObject *parent = nullptr);

    // Parse raw Thunderstore v1 package array JSON into sorted StorePackage entries.
    static QList<StorePackage> parseThunderstoreCatalog(const QByteArray &jsonBytes);

    // Parse Nexus v1 mod array JSON into StorePackage entries.
    static QList<StorePackage> parseNexusCatalog(const QByteArray &jsonBytes, const QString &domain);

    // Given a catalog and a target package fullName (e.g. "Author-Mod"), resolve the
    // full dependency chain in install order (dependencies first, target last).
    static QList<StorePackage> resolveDependencies(const QList<StorePackage> &catalog,
                                                   const QString &targetFullName);

    // Parse "Namespace-Name-1.2.3" dependency string into "Namespace-Name".
    static QString stripVersionFromDepString(const QString &depString);

    // Filter & sort a catalog in memory.
    static QList<StorePackage> filterAndSort(const QList<StorePackage> &catalog,
                                             const QString &query,
                                             const QString &sortBy,
                                             bool hideDeprecated = true);

    void fetchThunderstoreCatalog(const QString &communitySlug, bool forceRefresh = false);
    void fetchNexusTrending(const QString &nexusDomain, const QString &apiKey);
    void downloadToFile(const QString &url, const QString &destPath, const QVariantMap &context = {});

signals:
    void catalogReady(const QString &source, const QString &community, const QList<StorePackage> &packages);
    void catalogError(const QString &source, const QString &message);
    void downloadFinished(const QString &destPath, const QVariantMap &context);
    void downloadError(const QString &url, const QString &message, const QVariantMap &context);

private:
    QString m_cacheRoot;
    QNetworkAccessManager m_nam;
};
