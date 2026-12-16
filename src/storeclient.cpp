#include "storeclient.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <memory>

StoreClient::StoreClient(const QString &cacheRoot, QObject *parent)
    : QObject(parent),
      m_cacheRoot(cacheRoot.isEmpty()
                      ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                      : cacheRoot) {
    if (m_cacheRoot.isEmpty())
        m_cacheRoot = QDir::homePath() + "/.cache/modbox";
}

QString StoreClient::stripVersionFromDepString(const QString &depString) {
    const QString trimmed = depString.trimmed();
    const int lastDash = trimmed.lastIndexOf('-');
    if (lastDash <= 0)
        return trimmed;
    // Thunderstore format is Owner-PackageName-Major.Minor.Patch
    const QString suffix = trimmed.mid(lastDash + 1);
    if (!suffix.isEmpty() && suffix[0].isDigit())
        return trimmed.left(lastDash);
    return trimmed;
}

QList<StorePackage> StoreClient::parseThunderstoreCatalog(const QByteArray &jsonBytes) {
    QList<StorePackage> out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray())
        return out;

    const QJsonArray arr = doc.array();
    out.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        const QJsonObject obj = val.toObject();
        const QJsonArray versions = obj.value("versions").toArray();
        if (versions.isEmpty())
            continue;
        const QJsonObject latest = versions.first().toObject();

        StorePackage pkg;
        pkg.fullName = obj.value("full_name").toString();
        pkg.name = obj.value("name").toString();
        pkg.owner = obj.value("owner").toString();
        pkg.packageUrl = obj.value("package_url").toString();
        pkg.dateUpdated = obj.value("date_updated").toString();
        pkg.ratingScore = obj.value("rating_score").toInt();
        pkg.deprecated = obj.value("is_deprecated").toBool();
        pkg.source = QStringLiteral("thunderstore");

        for (const QJsonValue &c : obj.value("categories").toArray())
            pkg.categories << c.toString();

        pkg.latestVersion = latest.value("version_number").toString();
        pkg.description = latest.value("description").toString();
        pkg.downloadUrl = latest.value("download_url").toString();

        int totalDownloads = 0;
        for (const QJsonValue &v : versions)
            totalDownloads += v.toObject().value("downloads").toInt();
        pkg.downloads = totalDownloads;

        for (const QJsonValue &d : latest.value("dependencies").toArray())
            pkg.dependencies << d.toString();

        if (!pkg.fullName.isEmpty() && !pkg.downloadUrl.isEmpty())
            out.append(pkg);
    }
    return out;
}

QList<StorePackage> StoreClient::parseNexusCatalog(const QByteArray &jsonBytes, const QString &domain) {
    QList<StorePackage> out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray())
        return out;

    for (const QJsonValue &val : doc.array()) {
        const QJsonObject obj = val.toObject();
        const int modId = obj.value("mod_id").toInt();
        const QString name = obj.value("name").toString();
        if (modId <= 0 || name.isEmpty())
            continue;

        StorePackage pkg;
        pkg.source = QStringLiteral("nexus");
        pkg.owner = obj.value("author").toString();
        pkg.name = name;
        pkg.fullName = QStringLiteral("nexus-%1-%2").arg(domain).arg(modId);
        pkg.latestVersion = obj.value("version").toString("1.0.0");
        pkg.description = obj.value("summary").toString();
        pkg.downloads = obj.value("mod_downloads").toInt();
        pkg.ratingScore = obj.value("endorsement_count").toInt();
        pkg.dateUpdated = obj.value("updated_time").toString();
        pkg.packageUrl = QStringLiteral("https://www.nexusmods.com/%1/mods/%2").arg(domain).arg(modId);
        out.append(pkg);
    }
    return out;
}

QList<StorePackage> StoreClient::resolveDependencies(const QList<StorePackage> &catalog,
                                                     const QString &targetFullName) {
    QHash<QString, StorePackage> byKey;
    for (const StorePackage &p : catalog)
        byKey.insert(p.fullName.toLower(), p);

    QList<StorePackage> ordered;
    QSet<QString> visited;
    QSet<QString> visiting;

    std::function<void(const QString &)> dfs = [&](const QString &key) {
        const QString norm = stripVersionFromDepString(key).toLower();
        if (visited.contains(norm) || visiting.contains(norm))
            return;
        if (!byKey.contains(norm))
            return;
        visiting.insert(norm);
        const StorePackage &pkg = byKey.value(norm);
        for (const QString &dep : pkg.dependencies)
            dfs(dep);
        visiting.remove(norm);
        visited.insert(norm);
        ordered.append(pkg);
    };

    dfs(targetFullName);
    return ordered;
}

QList<StorePackage> StoreClient::filterAndSort(const QList<StorePackage> &catalog,
                                               const QString &query,
                                               const QString &sortBy,
                                               bool hideDeprecated) {
    const QString needle = query.trimmed().toLower();
    QList<StorePackage> filtered;
    for (const StorePackage &pkg : catalog) {
        if (hideDeprecated && pkg.deprecated)
            continue;
        if (!needle.isEmpty()) {
            const bool match = pkg.name.toLower().contains(needle)
                               || pkg.owner.toLower().contains(needle)
                               || pkg.description.toLower().contains(needle)
                               || pkg.fullName.toLower().contains(needle);
            if (!match)
                continue;
        }
        filtered.append(pkg);
    }

    if (sortBy == "rating") {
        std::sort(filtered.begin(), filtered.end(), [](const StorePackage &a, const StorePackage &b) {
            return a.ratingScore > b.ratingScore;
        });
    } else if (sortBy == "updated") {
        std::sort(filtered.begin(), filtered.end(), [](const StorePackage &a, const StorePackage &b) {
            return a.dateUpdated > b.dateUpdated;
        });
    } else {
        std::sort(filtered.begin(), filtered.end(), [](const StorePackage &a, const StorePackage &b) {
            return a.downloads > b.downloads;
        });
    }
    return filtered;
}

void StoreClient::fetchThunderstoreCatalog(const QString &communitySlug, bool forceRefresh) {
    const QString slug = communitySlug.trimmed().toLower();
    if (slug.isEmpty()) {
        emit catalogError(QStringLiteral("thunderstore"), QStringLiteral("No Thunderstore community configured for this game."));
        return;
    }

    const QString cachePath = m_cacheRoot + "/thunderstore-" + slug + ".json";
    if (!forceRefresh) {
        QFileInfo fi(cachePath);
        if (fi.exists() && fi.lastModified().secsTo(QDateTime::currentDateTime()) < 900) {
            QFile cached(cachePath);
            if (cached.open(QIODevice::ReadOnly)) {
                emit catalogReady(QStringLiteral("thunderstore"), slug, parseThunderstoreCatalog(cached.readAll()));
                return;
            }
        }
    }

    const QUrl url(QStringLiteral("https://thunderstore.io/c/%1/api/v1/package/").arg(slug));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1 (Omarchy Linux)").arg(MODBOX_VERSION));
    req.setTransferTimeout(20000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, slug, cachePath, locker]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit catalogError(QStringLiteral("thunderstore"),
                              QStringLiteral("Thunderstore request failed: ") + reply->errorString());
            return;
        }
        const QByteArray payload = reply->readAll();
        QDir().mkpath(QFileInfo(cachePath).absolutePath());
        QSaveFile out(cachePath);
        out.setDirectWriteFallback(false);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(payload);
            out.commit();
        }
        emit catalogReady(QStringLiteral("thunderstore"), slug, parseThunderstoreCatalog(payload));
    });
}

void StoreClient::fetchNexusTrending(const QString &nexusDomain, const QString &apiKey) {
    const QString domain = nexusDomain.trimmed().toLower();
    if (domain.isEmpty()) {
        emit catalogError(QStringLiteral("nexus"), QStringLiteral("No Nexus Mods domain configured for this game."));
        return;
    }
    if (apiKey.trimmed().isEmpty()) {
        emit catalogError(QStringLiteral("nexus"), QStringLiteral("Add a Nexus Mods API key in Settings to browse Nexus."));
        return;
    }

    const QUrl url(QStringLiteral("https://api.nexusmods.com/v1/games/%1/mods/trending.json").arg(domain));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setRawHeader("apikey", apiKey.trimmed().toUtf8());
    req.setTransferTimeout(15000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, domain, locker]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit catalogError(QStringLiteral("nexus"),
                              QStringLiteral("Nexus Mods request failed: ") + reply->errorString());
            return;
        }
        emit catalogReady(QStringLiteral("nexus"), domain, parseNexusCatalog(reply->readAll(), domain));
    });
}

void StoreClient::downloadToFile(const QString &urlStr, const QString &destPath, const QVariantMap &context) {
    const QUrl url(urlStr);
    if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http")) {
        emit downloadError(urlStr, QStringLiteral("Invalid download URL."), context);
        return;
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1 (Omarchy Linux)").arg(MODBOX_VERSION));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(60000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, urlStr, destPath, context, locker]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit downloadError(urlStr, reply->errorString(), context);
            return;
        }
        QDir().mkpath(QFileInfo(destPath).absolutePath());
        QSaveFile out(destPath);
        out.setDirectWriteFallback(false);
        if (!out.open(QIODevice::WriteOnly)) {
            emit downloadError(urlStr, QStringLiteral("Cannot open download destination: ") + out.errorString(), context);
            return;
        }
        out.write(reply->readAll());
        if (!out.commit()) {
            emit downloadError(urlStr, QStringLiteral("Cannot commit downloaded file: ") + out.errorString(), context);
            return;
        }
        emit downloadFinished(destPath, context);
    });
}
