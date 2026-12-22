#include "storeclient.h"

#include "pathsafety.h"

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
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cctype>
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

// Every object in a list, one at a time: the biggest game's mods as one document took 1.5 GB of
// memory. False when the text isn't a whole list of objects.
bool eachObject(const QByteArray &json, const std::function<void(const QJsonObject &)> &take) {
    qsizetype i = 0;
    while (i < json.size() && std::isspace(uchar(json[i])))
        ++i;
    if (i == json.size() || json[i] != '[')
        return false;
    qsizetype start = -1;
    int depth = 0;
    bool inText = false;
    for (++i; i < json.size(); ++i) {
        const char c = json[i];
        if (inText) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                inText = false;
        } else if (c == '"') {
            inText = true;
        } else if (c == '{' || c == '[') {
            if (depth++ == 0)
                start = i;
        } else if (c == '}' || c == ']') {
            if (depth == 0)
                return c == ']';
            if (--depth == 0) {
                const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromRawData(json.constData() + start, i - start + 1));
                if (!doc.isObject())
                    return false;
                take(doc.object());
            }
        }
    }
    return false;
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

StoreClient::~StoreClient() {
    for (QThread *reader : std::as_const(m_readers)) {
        reader->wait();
        delete reader;
    }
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
    const bool whole = eachObject(jsonBytes, [&](const QJsonObject &obj) {
        const QJsonArray versions = obj.value("versions").toArray();
        if (versions.isEmpty())
            return;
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
    });
    return whole ? out : QList<StorePackage>(); // Half a download is no catalog
}

// The catalog in Thunderstore's own layout, but only what Modbox reads: the full answer lists every
// old version and takes hundreds of megabytes for the big games.
QByteArray StoreClient::thunderstoreJson(const QList<StorePackage> &catalog) {
    QJsonArray out;
    for (const StorePackage &p : catalog) {
        const QJsonObject latest{{"version_number", p.latestVersion}, {"description", p.description}, {"download_url", p.downloadUrl}, {"icon", p.iconUrl},
                                 {"downloads", p.downloads}, {"dependencies", QJsonArray::fromStringList(p.dependencies)}};
        out.append(QJsonObject{{"full_name", p.fullName}, {"name", p.name}, {"owner", p.owner}, {"package_url", p.packageUrl},
                               {"date_updated", p.dateUpdated}, {"rating_score", p.ratingScore}, {"is_deprecated", p.deprecated},
                               {"categories", QJsonArray::fromStringList(p.categories)}, {"versions", QJsonArray{latest}}});
    }
    return QJsonDocument(out).toJson(QJsonDocument::Compact);
}

QList<StorePackage> StoreClient::parseNexusGraphQLCatalog(const QByteArray &jsonBytes, const QString &domain) {
    QList<StorePackage> out;
    const QJsonObject root = QJsonDocument::fromJson(jsonBytes).object();
    const QJsonArray nodes = root.value("data").toObject().value("mods").toObject().value("nodes").toArray();
    for (const QJsonValue &val : nodes) {
        const QJsonObject obj = val.toObject();
        const qint64 modId = obj.value("modId").toVariant().toLongLong();
        const QString name = obj.value("name").toString();
        if (modId <= 0 || name.isEmpty() || obj.value("adultContent").toBool())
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
        pkg.iconUrl = obj.value("thumbnailUrl").toString();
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

    int depth = 0;
    std::function<void(const QString &)> dfs = [&](const QString &key) {
        const QString norm = stripVersionFromDepString(key).toLower();
        if (visited.contains(norm) || visiting.contains(norm))
            return;
        if (!byKey.contains(norm) || depth > 200) // Real chains are a handful deep
            return;
        ++depth;
        visiting.insert(norm);
        const StorePackage &pkg = byKey.value(norm);
        for (const QString &dep : pkg.dependencies)
            dfs(dep);
        --depth;
        visiting.remove(norm);
        visited.insert(norm);
        ordered.append(pkg);
    };

    dfs(targetFullName);
    return ordered;
}

QString StoreClient::loaderFamily(const QString &fullName) {
    const QString known = GameDiscovery::packageLoader(fullName);
    if (known == "shimloader")
        return QStringLiteral("ue4ss");
    if (!known.isEmpty())
        return known.endsWith("melonloader") ? QStringLiteral("melonloader") : known;

    const QString name = fullName.mid(fullName.indexOf('-') + 1).toLower();
    // Plugins and helpers carry the loader's name too, so only its own packages count.
    if (name.startsWith("bepinexpack") || name == "bepinex" || name == "bepisloader")
        return QStringLiteral("bepinex");
    if (name == "unreal_shimloader" || name == "ue4ss" || name == "re-ue4ss")
        return QStringLiteral("ue4ss");
    static const QSet<QString> exact = {"lovely", "steamodded", "melonloader", "gdweave", "northstar", "hell2modding", "smapi", "me3"};
    return exact.contains(name) ? name : QString();
}

QString StoreClient::loaderFamily(const ModEntry &mod) {
    const QString named = loaderFamily(mod.id);
    if (!named.isEmpty())
        return named;
    const auto has = [&](QLatin1StringView path) {
        return std::any_of(mod.files.cbegin(), mod.files.cend(), [&](const QString &file) {
            return path.endsWith('/') ? file.startsWith(path, Qt::CaseInsensitive) : file.compare(path, Qt::CaseInsensitive) == 0;
        });
    };
    if ((has(QLatin1StringView("version.dll")) || has(QLatin1StringView("winhttp.dll"))) && has(QLatin1StringView("MelonLoader/")))
        return QStringLiteral("melonloader");
    if (has(QLatin1StringView("winmm.dll")) && has(QLatin1StringView("GDWeave/")))
        return QStringLiteral("gdweave");
    if (has(QLatin1StringView("StardewModdingAPI.dll")))
        return QStringLiteral("smapi");
    if (has(QLatin1StringView("bin/me3")) && has(QLatin1StringView("bin/win64/me3_mod_host.dll")))
        return QStringLiteral("me3");
    if ((has(QLatin1StringView("winhttp.dll")) || has(QLatin1StringView("libdoorstop.so"))) && has(QLatin1StringView("BepInEx/core/")))
        return QStringLiteral("bepinex");
    return {};
}

bool StoreClient::isSupportedLoader(const QString &family) {
    return family == "bepinex" || family == "lovely" || family == "steamodded" || family == "ue4ss"
        || family == "melonloader" || family == "gdweave" || family == "smapi" || family == "return-of-modding" || family == "hell2modding" || family == "me3";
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
    // BepInEx 6 for Linux crashes new IL2CPP games as they start, also when installed by hand
    // (Vampire Survivors with build 793, December 2026). Under Proton they get the Windows one.
    if (!build.isUnity || (build.il2cpp && (build.is32Bit || build.nativeLinux)))
        return pkg;
    pkg.owner = QStringLiteral("BepInEx");
    pkg.source = QStringLiteral("url");
    pkg.description = QStringLiteral("Unity mod loader installed by Modbox");
    if (build.nativeLinux) {
        pkg.name = QStringLiteral("BepInExPack_Linux");
        pkg.latestVersion = QStringLiteral("5.4.23.6");
        pkg.downloadUrl = QStringLiteral("https://github.com/BepInEx/BepInEx/releases/download/v%1/BepInEx_linux_%2_%1.zip")
                              .arg(pkg.latestVersion, build.is32Bit ? QStringLiteral("x86") : QStringLiteral("x64"));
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

StorePackage StoreClient::melonLoaderFor(const UnityBuild &build) {
    StorePackage pkg;
    if (!build.isUnity || build.nativeLinux)
        return pkg;
    pkg.owner = QStringLiteral("LavaGang");
    pkg.name = QStringLiteral("MelonLoader");
    pkg.fullName = QStringLiteral("LavaGang-MelonLoader");
    pkg.source = QStringLiteral("url");
    pkg.description = QStringLiteral("Unity mod loader installed by Modbox");
    pkg.latestVersion = QStringLiteral("0.7.3");
    pkg.downloadUrl = QStringLiteral("https://thunderstore.io/package/download/LavaGang/MelonLoader/%1/").arg(pkg.latestVersion);
    return installable(pkg, build);
}

StorePackage StoreClient::gdWeavePackage() {
    StorePackage pkg;
    pkg.owner = QStringLiteral("NotNet");
    pkg.name = QStringLiteral("GDWeave");
    pkg.fullName = QStringLiteral("NotNet-GDWeave");
    pkg.source = QStringLiteral("url");
    pkg.description = QStringLiteral("Godot mod loader installed by Modbox");
    pkg.latestVersion = QStringLiteral("2.0.14");
    pkg.downloadUrl = QStringLiteral("https://github.com/NotNite/GDWeave/releases/download/v%1/GDWeave.zip").arg(pkg.latestVersion);
    return pkg;
}

StorePackage StoreClient::smapiPackage() {
    return githubPackage(*githubTool(QStringLiteral("Pathoschild-SMAPI")));
}

const QList<GithubTool> &StoreClient::githubTools() {
    static const QList<GithubTool> tools = {
        {"Pathoschild-SMAPI", "SMAPI", "Pathoschild", "Pathoschild/SMAPI", "^SMAPI-[0-9.]+-installer\\.zip$", "4.5.2",
         "https://github.com/Pathoschild/SMAPI/releases/download/4.5.2/SMAPI-4.5.2-installer.zip"},
        {"red4ext", "RED4ext", "wopss", "wopss/RED4ext", "^red4ext-[0-9.]+\\.zip$", "1.32.1",
         "https://github.com/wopss/RED4ext/releases/download/v1.32.1/red4ext-1.32.1.zip"},
        {"cet", "Cyber Engine Tweaks", "maximegmd", "maximegmd/CyberEngineTweaks", "^cet_[0-9_]+\\.zip$", "1.39.2",
         "https://github.com/maximegmd/CyberEngineTweaks/releases/download/v1.39.2/cet_1_39_2.zip"},
        {"redscript", "redscript", "jac3km4", "jac3km4/redscript", "^redscript-v?[0-9.]+-windows\\.zip$", "1.0.5",
         "https://github.com/jac3km4/redscript/releases/download/v1.0.5/redscript-v1.0.5-windows.zip"},
        {"ArchiveXL", "ArchiveXL", "psiberx", "psiberx/cp2077-archive-xl", "^ArchiveXL-[0-9.]+\\.zip$", "1.29.1",
         "https://github.com/psiberx/cp2077-archive-xl/releases/download/v1.29.1/ArchiveXL-1.29.1.zip"},
        {"TweakXL", "TweakXL", "psiberx", "psiberx/cp2077-tweak-xl", "^TweakXL-[0-9.]+\\.zip$", "1.13.1",
         "https://github.com/psiberx/cp2077-tweak-xl/releases/download/v1.13.1/TweakXL-1.13.1.zip"},
        {"Codeware", "Codeware", "psiberx", "psiberx/cp2077-codeware", "^Codeware-[0-9.]+\\.zip$", "1.22.2",
         "https://github.com/psiberx/cp2077-codeware/releases/download/v1.22.2/Codeware-1.22.2.zip"},
        {"xNVSE", "xNVSE", "xNVSE", "xNVSE/NVSE", "^nvse_[0-9]+_[0-9]+_[0-9]+\\.7z$", "6.4.9",
         "https://github.com/xNVSE/NVSE/releases/download/6.4.9/nvse_6_4_9.7z"},
        {"me3", "me3", "garyttierney", "garyttierney/me3", "^me3-linux-amd64\\.tar\\.gz$", "0.13.0",
         "https://github.com/garyttierney/me3/releases/download/v0.13.0/me3-linux-amd64.tar.gz"},
    };
    return tools;
}

const GithubTool *StoreClient::githubTool(const QString &modId) {
    for (const GithubTool &tool : githubTools()) {
        if (tool.id.compare(modId, Qt::CaseInsensitive) == 0)
            return &tool;
    }
    return nullptr;
}

QList<GithubTool> StoreClient::cyberpunkTools() {
    QList<GithubTool> tools;
    for (const char *id : {"red4ext", "cet", "redscript", "ArchiveXL", "TweakXL", "Codeware"})
        tools << *githubTool(QLatin1StringView(id));
    return tools;
}

StorePackage StoreClient::githubPackage(const GithubTool &tool) {
    StorePackage pkg;
    pkg.fullName = tool.id;
    pkg.name = tool.name;
    pkg.owner = tool.owner;
    pkg.source = QStringLiteral("url");
    pkg.packageUrl = "https://github.com/" + tool.repo;
    pkg.latestVersion = tool.version;
    pkg.downloadUrl = tool.url;
    return pkg;
}

StorePackage StoreClient::githubPackage(const GithubTool &tool, const QByteArray &latestRelease, const QString &web) {
    const QJsonObject release = QJsonDocument::fromJson(latestRelease).object();
    if (release.value("draft").toBool() || release.value("prerelease").toBool())
        return {};
    QString version = release.value("tag_name").toString().trimmed();
    if (version.startsWith('v', Qt::CaseInsensitive))
        version.remove(0, 1);
    static const QRegularExpression plain(QStringLiteral("^[0-9]+(?:\\.[0-9]+){0,3}$"));
    if (!plain.match(version).hasMatch())
        return {};
    const QRegularExpression asset(tool.asset);
    // Only from the tool's own releases, whatever the answer says
    const QString from = web + "/" + tool.repo + "/releases/download/";
    for (const QJsonValue &v : release.value("assets").toArray()) {
        const QString name = v.toObject().value("name").toString(), url = v.toObject().value("browser_download_url").toString();
        if (asset.match(name).hasMatch() && url.startsWith(from) && !url.contains("..")) {
            StorePackage pkg = githubPackage(tool);
            pkg.latestVersion = version;
            pkg.downloadUrl = url;
            return pkg;
        }
    }
    return {};
}

StorePackage StoreClient::installable(const StorePackage &pkg, const UnityBuild &build) {
    // Thunderstore's BepInEx is for Windows. The Linux one keeps the name, so mods that depend on
    // it still find it installed.
    if (build.nativeLinux && loaderFamily(pkg.fullName) == "bepinex") {
        StorePackage native = bepInExFor(build);
        if (native.fullName.isEmpty())
            return pkg;
        native.fullName = pkg.fullName;
        return native;
    }
    // Thunderstore only carries the 64-bit build; the project's releases have both.
    if (build.is32Bit && pkg.fullName.compare("LavaGang-MelonLoader", Qt::CaseInsensitive) == 0) {
        StorePackage x86 = pkg;
        x86.source = QStringLiteral("url");
        x86.downloadUrl = QStringLiteral("https://github.com/LavaGang/MelonLoader/releases/download/v%1/MelonLoader.x86.zip").arg(pkg.latestVersion);
        return x86;
    }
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

    const QString cachePath = childFile(m_cacheRoot, "thunderstore-" + slug + ".json");
    if (cachePath.isEmpty()) {
        emit catalogUnavailable(QStringLiteral("thunderstore"), slug,
                                QStringLiteral("This game's Thunderstore name can't be used."));
        return;
    }
    if (!forceRefresh) {
        QFileInfo fi(cachePath);
        if (fi.exists() && fi.lastModified().secsTo(QDateTime::currentDateTime()) < 900) {
            QFile cached(cachePath);
            if (cached.open(QIODevice::ReadOnly)) {
                if (fi.size() < 2 * 1024 * 1024) { // At once, without a flash of "Loading"
                    emit catalogReady(QStringLiteral("thunderstore"), slug, parseThunderstoreCatalog(cached.readAll()));
                    return;
                }
                cached.close();
                readCatalog(slug, [cachePath] {
                    QFile file(cachePath);
                    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
                }, {});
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

        readCatalog(slug, [payload] { return payload; }, cachePath);
    });
}

void StoreClient::readCatalog(const QString &slug, const std::function<QByteArray()> &json, const QString &saveTo) {
    auto packages = std::make_shared<QList<StorePackage>>();
    QThread *reader = QThread::create([packages, json, saveTo] {
        *packages = parseThunderstoreCatalog(json());
        if (saveTo.isEmpty() || packages->isEmpty())
            return;
        QDir().mkpath(QFileInfo(saveTo).absolutePath());
        QSaveFile out(saveTo);
        out.setDirectWriteFallback(false);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(thunderstoreJson(*packages));
            out.commit();
        }
    });
    m_readers.insert(reader);
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(reader, &QThread::finished, this, [this, reader, packages, slug, locker] {
        m_readers.remove(reader);
        reader->deleteLater();
        if (packages->isEmpty())
            emit catalogUnavailable(QStringLiteral("thunderstore"), slug,
                                    QStringLiteral("No mods are currently listed in the '%1' Thunderstore community.").arg(slug));
        else
            emit catalogReady(QStringLiteral("thunderstore"), slug, *packages);
    });
    reader->start(QThread::LowPriority);
}

void StoreClient::fetchNexusCatalog(const QString &nexusDomain, const QString &query, const QString &sortBy) {
    const QString domain = nexusDomain.trimmed().toLower();
    if (m_nexusReply)
        m_nexusReply->abort();
    if (domain.isEmpty()) {
        emit catalogUnavailable(QStringLiteral("nexus"), QString(), tr("Modbox doesn't know this game's page on Nexus Mods. You can fill it in under Share & Settings."));
        return;
    }

    const QString name = query.trimmed();
    const bool search = name.size() >= 2; // Nexus finds nothing for a single letter
    const QString sort = sortBy == "rating" ? QStringLiteral("endorsements") : sortBy == "updated" ? QStringLiteral("updatedAt") : QStringLiteral("downloads");
    QJsonObject variables{{"domain", domain}};
    if (search)
        variables.insert("name", name);
    const QString question = QStringLiteral("query($domain: String!%1) { mods(filter: { gameDomainName: { value: $domain }, adultContent: { value: false }%2 }, "
                                            "count: 50, sort: { %3: { direction: DESC } }) { nodes { modId name summary version author "
                                            "endorsements downloads thumbnailUrl adultContent updatedAt } } }")
                                 .arg(search ? ", $name: String!" : "", search ? ", name: { value: $name, op: WILDCARD }" : "", sort);

    QNetworkRequest req(QUrl(m_nexusUrl + "/v2/graphql"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.post(req, QJsonDocument(QJsonObject{{"query", question}, {"variables", variables}}).toJson(QJsonDocument::Compact));
    m_nexusReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, domain, search, locker] {
        reply->deleteLater();
        if (reply != m_nexusReply || reply->error() == QNetworkReply::OperationCanceledError)
            return; // A newer search took its place
        const QByteArray body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError || !QJsonDocument::fromJson(body).object().value("data").isObject()) {
            emit catalogError(QStringLiteral("nexus"), domain, tr("Can't reach Nexus Mods right now. Try again in a moment."));
            return;
        }
        const QList<StorePackage> found = parseNexusGraphQLCatalog(body, domain);
        if (found.isEmpty() && !search)
            emit catalogUnavailable(QStringLiteral("nexus"), domain, tr("Nexus Mods has no mods for this game."));
        else
            emit catalogReady(QStringLiteral("nexus"), domain, found);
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

    QDir().mkpath(QFileInfo(destPath).absolutePath());
    auto out = std::make_shared<QSaveFile>(destPath);
    out->setDirectWriteFallback(false);
    if (!out->open(QIODevice::WriteOnly)) {
        emit downloadError(urlStr, QStringLiteral("Cannot open download destination: ") + out->errorString(), context);
        return;
    }

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    // Straight to disk: some mods are bigger than the memory.
    reply->setReadBufferSize(4 * 1024 * 1024);
    const auto save = [reply, out] {
        const QByteArray data = reply->readAll();
        if (out->error() == QFileDevice::NoError && out->write(data) != data.size())
            reply->abort();
    };
    connect(reply, &QNetworkReply::readyRead, this, save);
    connect(reply, &QNetworkReply::finished, this, [this, reply, urlStr, destPath, context, locker, out, save]() {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError)
            save();
        if (out->error() != QFileDevice::NoError) {
            emit downloadError(urlStr, QStringLiteral("Cannot save the download: ") + out->errorString(), context);
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            emit downloadError(urlStr, reply->errorString(), context);
            return;
        }
        if (!out->commit()) {
            emit downloadError(urlStr, QStringLiteral("Cannot save the download: ") + out->errorString(), context);
            return;
        }
        emit downloadFinished(destPath, context);
    });
}
