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

namespace {

bool isModManagerPackage(const StorePackage &pkg) {
    static const QSet<QString> managers = {
        "ebkr-r2modman",
        "ebkr-r2modmanplus",
        "kesomannen-galemodmanager",
    };
    return managers.contains(pkg.fullName.toLower());
}

} // namespace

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
    const QString suffix = trimmed.mid(lastDash + 1);
    if (!suffix.isEmpty() && suffix[0].isDigit())
        return trimmed.left(lastDash);
    return trimmed;
}

bool StoreClient::isUnavailableCommunityError(int httpStatus, const QByteArray &body) {
    if (httpStatus == 404 || httpStatus == 503)
        return true;
    const QByteArray lower = body.toLower();
    return lower.contains("no cache available") || lower.contains("not found");
}

QList<ThunderstoreCommunity> StoreClient::parseThunderstoreCommunities(const QByteArray &jsonBytes,
                                                                       QString *nextLinkOut) {
    QList<ThunderstoreCommunity> out;
    const QJsonObject obj = QJsonDocument::fromJson(jsonBytes).object();
    if (nextLinkOut)
        *nextLinkOut = obj.value("pagination").toObject().value("next_link").toString();

    for (const QJsonValue &val : obj.value("results").toArray()) {
        const QJsonObject c = val.toObject();
        ThunderstoreCommunity item;
        item.identifier = c.value("identifier").toString();
        item.name = c.value("name").toString();
        if (!item.identifier.isEmpty() && !item.name.isEmpty())
            out.append(item);
    }
    return out;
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
        pkg.iconUrl = latest.value("icon").toString();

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
        pkg.iconUrl = obj.value("picture_url").toString();
        pkg.packageUrl = QStringLiteral("https://www.nexusmods.com/%1/mods/%2").arg(domain).arg(modId);
        out.append(pkg);
    }
    return out;
}

QList<StorePackage> StoreClient::parseNexusGraphQLCatalog(const QByteArray &jsonBytes, const QString &domain) {
    QList<StorePackage> out;
    const QJsonObject root = QJsonDocument::fromJson(jsonBytes).object();
    const QJsonArray nodes = root.value("data").toObject().value("mods").toObject().value("nodes").toArray();
    for (const QJsonValue &val : nodes) {
        const QJsonObject obj = val.toObject();
        const qint64 modId = obj.value("modId").toVariant().toLongLong();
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
        pkg.downloads = obj.value("downloads").toInt();
        pkg.ratingScore = obj.value("endorsements").toInt();
        pkg.dateUpdated = obj.value("updatedAt").toString();
        pkg.iconUrl = obj.value("pictureUrl").toString();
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

QString StoreClient::loaderFamily(const QString &fullName) {
    const QString name = fullName.mid(fullName.indexOf('-') + 1).toLower();
    // Plugins and helpers carry the loader's name too, so only its own packages count.
    if (name.startsWith("bepinexpack") || name == "bepinex")
        return QStringLiteral("bepinex");
    if (name == "unreal_shimloader" || name == "ue4ss" || name == "re-ue4ss")
        return QStringLiteral("ue4ss");
    static const QSet<QString> exact = {"lovely", "steamodded", "melonloader", "gdweave", "northstar", "hell2modding"};
    return exact.contains(name) ? name : QString();
}

bool StoreClient::isSupportedLoader(const QString &family) {
    return family == "bepinex" || family == "lovely" || family == "steamodded" || family == "ue4ss";
}

QList<StorePackage> StoreClient::detectCoreLoaderPackages(const QList<StorePackage> &catalog) {
    QHash<QString, int> dependents;
    for (const StorePackage &p : catalog) {
        QSet<QString> seen;
        for (const QString &dep : p.dependencies)
            seen.insert(stripVersionFromDepString(dep).toLower());
        for (const QString &key : std::as_const(seen))
            ++dependents[key];
    }

    const StorePackage *loader = nullptr;
    const StorePackage *steamodded = nullptr;
    for (const StorePackage &p : catalog) {
        const QString family = p.deprecated ? QString() : loaderFamily(p.fullName);
        if (family.isEmpty())
            continue;
        if (family == "steamodded") {
            steamodded = &p;
            continue;
        }
        const auto rank = [&](const StorePackage &c) {
            return std::make_pair(dependents.value(c.fullName.toLower()), c.downloads);
        };
        if (!loader || rank(p) > rank(*loader))
            loader = &p;
    }
    if (!loader)
        return {};

    QList<StorePackage> result = resolveDependencies(catalog, loader->fullName);
    // Lovely only injects; nearly every Balatro mod also needs the Steamodded framework.
    if (steamodded && loaderFamily(loader->fullName) == "lovely") {
        for (const StorePackage &pkg : resolveDependencies(catalog, steamodded->fullName)) {
            const bool known = std::any_of(result.cbegin(), result.cend(), [&](const StorePackage &r) {
                return r.fullName == pkg.fullName;
            });
            if (!known)
                result.append(pkg);
        }
    }
    return result;
}

StorePackage StoreClient::bepInExFor(const UnityBuild &build) {
    StorePackage pkg;
    if (!build.isUnity || (build.il2cpp && build.is32Bit))
        return pkg;
    pkg.owner = QStringLiteral("BepInEx");
    pkg.source = QStringLiteral("url");
    pkg.description = QStringLiteral("Unity mod loader installed by Modbox");
    if (build.nativeLinux) {
        if (build.il2cpp) {
            pkg.name = QStringLiteral("BepInExPack_IL2CPP_Linux");
            pkg.latestVersion = QStringLiteral("6.0.0-be.793");
            pkg.downloadUrl = QStringLiteral("https://builds.bepinex.dev/projects/bepinex_be/793/BepInEx-Unity.IL2CPP-linux-x64-6.0.0-be.793%2Bdbc82f0.zip");
        } else {
            pkg.name = QStringLiteral("BepInExPack_Linux");
            pkg.latestVersion = QStringLiteral("5.4.23.6");
            pkg.downloadUrl = QStringLiteral("https://github.com/BepInEx/BepInEx/releases/download/v%1/BepInEx_linux_%2_%1.zip")
                                  .arg(pkg.latestVersion, build.is32Bit ? QStringLiteral("x86") : QStringLiteral("x64"));
        }
    } else if (build.il2cpp) {
        pkg.name = QStringLiteral("BepInExPack_IL2CPP");
        pkg.latestVersion = QStringLiteral("6.0.788");
        pkg.downloadUrl = QStringLiteral("https://thunderstore.io/package/download/BepInEx/BepInExPack_IL2CPP/%1/").arg(pkg.latestVersion);
    } else {
        pkg.name = QStringLiteral("BepInExPack");
        pkg.latestVersion = QStringLiteral("5.4.23.6");
        pkg.downloadUrl = QStringLiteral("https://github.com/BepInEx/BepInEx/releases/download/v%1/BepInEx_win_%2_%1.zip")
                              .arg(pkg.latestVersion, build.is32Bit ? QStringLiteral("x86") : QStringLiteral("x64"));
    }
    pkg.fullName = pkg.owner + "-" + pkg.name;
    return pkg;
}

StorePackage StoreClient::installable(const StorePackage &pkg) {
    if (pkg.fullName.compare("Thunderstore-unreal_shimloader", Qt::CaseInsensitive) != 0)
        return pkg;
    // The shim needs launch arguments only r2modman passes; its README sends everyone else to
    // UE4SS itself. The name stays, so mods that depend on it still find it installed.
    StorePackage ue4ss = pkg;
    ue4ss.name = QStringLiteral("UE4SS");
    ue4ss.owner = QStringLiteral("UE4SS-RE");
    ue4ss.latestVersion = QStringLiteral("4.0.0");
    ue4ss.source = QStringLiteral("url");
    ue4ss.description = QStringLiteral("Unreal Engine mod loader installed by Modbox");
    ue4ss.downloadUrl = QStringLiteral("https://github.com/UE4SS-RE/RE-UE4SS/releases/download/v%1/UE4SS_v%1.zip").arg(ue4ss.latestVersion);
    return ue4ss;
}

QList<StorePackage> StoreClient::filterAndSort(const QList<StorePackage> &catalog,
                                               const QString &query,
                                               const QString &sortBy,
                                               bool hideDeprecated,
                                               bool hideModManagers) {
    const QString needle = query.trimmed().toLower();
    QList<StorePackage> filtered;
    for (const StorePackage &pkg : catalog) {
        if (hideDeprecated && pkg.deprecated)
            continue;
        if (hideModManagers && needle.isEmpty() && isModManagerPackage(pkg))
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

void StoreClient::fetchThunderstoreCommunities(bool forceRefresh) {
    const QString cachePath = m_cacheRoot + "/thunderstore-communities.json";
    if (!forceRefresh) {
        QFileInfo fi(cachePath);
        if (fi.exists() && fi.lastModified().secsTo(QDateTime::currentDateTime()) < 86400) {
            QFile cached(cachePath);
            if (cached.open(QIODevice::ReadOnly)) {
                QList<ThunderstoreCommunity> items;
                for (const QJsonValue &v : QJsonDocument::fromJson(cached.readAll()).array()) {
                    const QJsonObject o = v.toObject();
                    items.append({o.value("identifier").toString(), o.value("name").toString()});
                }
                if (!items.isEmpty()) {
                    emit communitiesReady(items);
                    return;
                }
            }
        }
    }
    fetchCommunitiesPage(QUrl("https://thunderstore.io/api/experimental/community/"), {}, 8);
}

void StoreClient::fetchCommunitiesPage(const QUrl &url, QList<ThunderstoreCommunity> accumulated, int pagesLeft) {
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1 (Omarchy Linux)").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, accumulated, pagesLeft, locker]() mutable {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            if (!accumulated.isEmpty())
                emit communitiesReady(accumulated);
            return;
        }
        QString nextLink;
        accumulated.append(parseThunderstoreCommunities(reply->readAll(), &nextLink));
        if (!nextLink.isEmpty() && pagesLeft > 1) {
            fetchCommunitiesPage(QUrl(nextLink), accumulated, pagesLeft - 1);
            return;
        }
        std::sort(accumulated.begin(), accumulated.end(), [](const ThunderstoreCommunity &a, const ThunderstoreCommunity &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });

        QJsonArray arr;
        for (const ThunderstoreCommunity &c : accumulated)
            arr.append(QJsonObject{{"identifier", c.identifier}, {"name", c.name}});
        const QString cachePath = m_cacheRoot + "/thunderstore-communities.json";
        QDir().mkpath(QFileInfo(cachePath).absolutePath());
        QSaveFile out(cachePath);
        out.setDirectWriteFallback(false);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
            out.commit();
        }
        emit communitiesReady(accumulated);
    });
}

void StoreClient::fetchThunderstoreCatalog(const QString &communitySlug, bool forceRefresh) {
    const QString slug = communitySlug.trimmed().toLower();
    if (slug.isEmpty()) {
        emit catalogUnavailable(QStringLiteral("thunderstore"), QString(),
                                QStringLiteral("This game doesn't have a Thunderstore community linked yet."));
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
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray payload = reply->readAll();

        if (reply->error() != QNetworkReply::NoError) {
            if (isUnavailableCommunityError(httpStatus, payload)) {
                emit catalogUnavailable(
                    QStringLiteral("thunderstore"),
                    slug,
                    QStringLiteral("Thunderstore doesn't have an active mod catalog for '%1'. Use Nexus Mods, Steam Workshop, or drag-and-drop a downloaded mod instead.").arg(slug));
                return;
            }
            emit catalogError(QStringLiteral("thunderstore"),
                              slug,
                              QStringLiteral("Could not reach Thunderstore right now (%1). Check your connection or install a local archive.").arg(reply->errorString()));
            return;
        }

        const QList<StorePackage> parsed = parseThunderstoreCatalog(payload);
        if (parsed.isEmpty()) {
            emit catalogUnavailable(
                QStringLiteral("thunderstore"),
                slug,
                QStringLiteral("No mods are currently listed in the '%1' Thunderstore community.").arg(slug));
            return;
        }

        QDir().mkpath(QFileInfo(cachePath).absolutePath());
        QSaveFile out(cachePath);
        out.setDirectWriteFallback(false);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(payload);
            out.commit();
        }
        emit catalogReady(QStringLiteral("thunderstore"), slug, parsed);
    });
}

void StoreClient::fetchNexusCatalog(const QString &nexusDomain,
                                    const QString &searchQuery,
                                    const QString &sortBy,
                                    const QString &apiKey) {
    const QString domain = nexusDomain.trimmed().toLower();
    if (domain.isEmpty()) {
        emit catalogUnavailable(QStringLiteral("nexus"), QString(),
                                QStringLiteral("Set a Nexus Mods game domain in Share & Settings to browse Nexus Mods here."));
        return;
    }

    const QString trimmedQuery = searchQuery.trimmed();
    const QString sortField = sortBy == "rating" ? QStringLiteral("endorsements")
                              : sortBy == "updated" ? QStringLiteral("updatedAt")
                                                    : QStringLiteral("downloads");

    QJsonObject variables{{"domain", domain}};
    QString queryStr;
    if (trimmedQuery.size() >= 2) {
        variables.insert("name", trimmedQuery);
        queryStr = QStringLiteral(
            "query($domain: String!, $name: String!) { "
            "mods(filter: { gameDomainName: { value: $domain }, name: { value: $name, op: WILDCARD } }, "
            "count: 50, sort: { %1: { direction: DESC } }) { "
            "nodes { modId name summary version author endorsements downloads pictureUrl updatedAt } } }")
            .arg(sortField);
    } else {
        queryStr = QStringLiteral(
            "query($domain: String!) { "
            "mods(filter: { gameDomainName: { value: $domain } }, "
            "count: 50, sort: { %1: { direction: DESC } }) { "
            "nodes { modId name summary version author endorsements downloads pictureUrl updatedAt } } }")
            .arg(sortField);
    }

    QNetworkRequest req(QUrl(QStringLiteral("https://api.nexusmods.com/v2/graphql")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    if (!apiKey.trimmed().isEmpty())
        req.setRawHeader("apikey", apiKey.trimmed().toUtf8());
    req.setTransferTimeout(15000);

    const QByteArray payload = QJsonDocument(QJsonObject{{"query", queryStr}, {"variables", variables}})
                                   .toJson(QJsonDocument::Compact);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.post(req, payload);
    connect(reply, &QNetworkReply::finished, this, [this, reply, domain, apiKey, trimmedQuery, locker]() {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError) {
            if (!apiKey.trimmed().isEmpty() && trimmedQuery.isEmpty()) {
                fetchNexusTrending(domain, apiKey);
                return;
            }
            emit catalogError(QStringLiteral("nexus"),
                              domain,
                              QStringLiteral("Could not reach Nexus Mods right now (%1).").arg(reply->errorString()));
            return;
        }
        const QList<StorePackage> pkgs = parseNexusGraphQLCatalog(body, domain);
        if (pkgs.isEmpty() && trimmedQuery.isEmpty()) {
            if (!apiKey.trimmed().isEmpty()) {
                fetchNexusTrending(domain, apiKey);
                return;
            }
            emit catalogUnavailable(QStringLiteral("nexus"), domain,
                                    QStringLiteral("No Nexus Mods entries were returned for '%1'.").arg(domain));
            return;
        }
        emit catalogReady(QStringLiteral("nexus"), domain, pkgs);
    });
}

void StoreClient::fetchNexusTrending(const QString &nexusDomain, const QString &apiKey) {
    const QString domain = nexusDomain.trimmed().toLower();
    if (domain.isEmpty()) {
        emit catalogUnavailable(QStringLiteral("nexus"), QString(),
                                QStringLiteral("Set a Nexus Mods game domain in Share & Settings to browse Nexus Mods here."));
        return;
    }
    if (apiKey.trimmed().isEmpty()) {
        emit catalogUnavailable(QStringLiteral("nexus"), domain,
                                QStringLiteral("Add your free Nexus Mods personal API key in Share & Settings — or click Open on Nexus Mods to download and drop mods directly into Modbox."));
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
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError) {
            if (httpStatus == 401 || httpStatus == 403) {
                emit catalogUnavailable(QStringLiteral("nexus"), domain,
                                        QStringLiteral("Nexus Mods rejected the API key. Double-check it in Share & Settings, or open Nexus in your browser."));
                return;
            }
            if (isUnavailableCommunityError(httpStatus, body)) {
                emit catalogUnavailable(QStringLiteral("nexus"), domain,
                                        QStringLiteral("No Nexus Mods page found for '%1'.").arg(domain));
                return;
            }
            emit catalogError(QStringLiteral("nexus"),
                              domain,
                              QStringLiteral("Could not reach Nexus Mods right now (%1).").arg(reply->errorString()));
            return;
        }
        emit catalogReady(QStringLiteral("nexus"), domain, parseNexusCatalog(body, domain));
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
