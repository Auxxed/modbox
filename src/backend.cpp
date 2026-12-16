#include "backend.h"

#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <algorithm>
#include <memory>
#include <utility>

#include "configeditor.h"
#include "protonbridge.h"

Backend::Backend(const DiscoveryPaths &paths, const QString &dataRoot, bool autoDiscover, QObject *parent)
    : QObject(parent),
      m_paths(paths),
      m_deployer(dataRoot),
      m_store(m_deployer.dataRoot() + "/cache", this),
      m_packSync(this) {
    m_settingsPath = m_deployer.dataRoot() + "/settings.json";
    loadSettings();

    connect(&m_store, &StoreClient::communitiesReady, this,
            [this](const QList<ThunderstoreCommunity> &communities) {
                m_communities = communities;
                if (std::exchange(m_rematchGames, false))
                    rescanGames();
                emit linkedCommunityChanged();
            });

    connect(&m_store, &StoreClient::catalogReady, this,
            [this](const QString &source, const QString &community, const QList<StorePackage> &packages) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = false;
                    m_storeUnavailableReason.clear();
                    m_rawCatalog = packages;
                    m_storeStatus = tr("%1 mods available on %2").arg(packages.size()).arg(source);
                    emit storeChanged();
                }
                if (source == "thunderstore") {
                    const GameEntry *cur = selectedGame();
                    if (cur && !cur->thunderstoreSlug.isEmpty()
                        && community.compare(cur->thunderstoreSlug, Qt::CaseInsensitive) == 0) {
                        m_updateCatalog.clear();
                        m_updateCatalogSlug = cur->thunderstoreSlug.toLower();
                        for (const StorePackage &pkg : packages)
                            m_updateCatalog.insert(pkg.fullName.toLower(), pkg);
                        emit profileStateChanged();
                        emit storeChanged();
                    }
                    if (!m_checkingUpdatesSlug.isEmpty()
                        && community.compare(m_checkingUpdatesSlug, Qt::CaseInsensitive) == 0) {
                        m_checkingUpdatesSlug.clear();
                        const int count = outdatedModCount();
                        if (count > 0)
                            setStatus(tr("%1 mod update(s) available.").arg(count));
                        else
                            setStatus(tr("All mods are up to date."));
                    }
                }
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_setup.catalogSlug.clear();
                    installSetupPackages(StoreClient::detectCoreLoaderPackages(packages));
                }
                if (source == "thunderstore" && !m_r2Import.catalogSlug.isEmpty()
                    && community.compare(m_r2Import.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_r2Import.catalogSlug.clear();
                    queueR2ImportPackages(packages);
                }
            });

    connect(&m_store, &StoreClient::catalogUnavailable, this,
            [this](const QString &source, const QString &community, const QString &reason) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = true;
                    m_storeUnavailableReason = reason;
                    m_rawCatalog.clear();
                    m_storeStatus.clear();
                    emit storeChanged();
                }
                if (source == "thunderstore" && !m_checkingUpdatesSlug.isEmpty()
                    && community.compare(m_checkingUpdatesSlug, Qt::CaseInsensitive) == 0) {
                    m_checkingUpdatesSlug.clear();
                    setStatus(reason, true);
                }
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(reason);
                if (source == "thunderstore" && !m_r2Import.catalogSlug.isEmpty()
                    && community.compare(m_r2Import.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_r2Import.catalogSlug.clear();
                    queueR2ImportPackages({});
                }
            });

    connect(&m_store, &StoreClient::catalogError, this,
            [this](const QString &source, const QString &community, const QString &message) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = true;
                    m_storeUnavailableReason = message;
                    m_rawCatalog.clear();
                    m_storeStatus.clear();
                    emit storeChanged();
                }
                if (source == "thunderstore" && !m_checkingUpdatesSlug.isEmpty()
                    && community.compare(m_checkingUpdatesSlug, Qt::CaseInsensitive) == 0) {
                    m_checkingUpdatesSlug.clear();
                    setStatus(message, true);
                }
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(message);
                if (source == "thunderstore" && !m_r2Import.catalogSlug.isEmpty()
                    && community.compare(m_r2Import.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_r2Import.catalogSlug.clear();
                    queueR2ImportPackages({});
                }
            });

    connect(&m_store, &StoreClient::downloadFinished, this, [this](const QString &destPath, const QVariantMap &ctx) {
        const QString kind = ctx.value("kind").toString();
        if (kind == "store_pkg") {
            m_downloading = false;
            const GameEntry *g = gameById(ctx.value("gameId").toString());
            const bool isSetup = ctx.value("isSetup").toBool();
            const bool isR2Import = ctx.value("isR2Import").toBool();
            const bool enabled = ctx.value("enabled", true).toBool();
            if (!g) {
                if (isSetup)
                    failSetup(tr("That game is no longer in the list."));
                if (isR2Import)
                    ++m_r2Import.failedCount;
                processDownloadQueue();
                return;
            }
            const GameEntry targetGame = *g;
            const QString prof = ctx.value("profile").toString();
            ModEntry hint;
            hint.id = ctx.value("fullName").toString();
            hint.name = ctx.value("name").toString();
            hint.author = ctx.value("owner").toString();
            hint.version = ctx.value("version").toString();
            hint.description = ctx.value("description").toString();
            hint.source = ctx.value("source", QStringLiteral("thunderstore")).toString();
            hint.sourceRef = hint.id + "-" + hint.version;
            hint.dependencies = ctx.value("dependencies").toStringList();

            QString err;
            ModEntry installed;
            bool ok = m_deployer.installFromPath(targetGame, prof, destPath, hint, &installed, &err);
            if (ok && !enabled)
                m_deployer.setModEnabled(targetGame.id, prof, installed.id, false);
            if (ok && !isR2Import) {
                const DeployResult res = m_deployer.deployProfile(targetGame, prof, isSetup || m_autoPatchProton);
                ok = res.ok;
                err = res.message;
            }
            refreshGame(targetGame.id);
            reloadCurrentGameState();
            emit storeChanged();
            if (isSetup) {
                if (ok)
                    m_setup.installed << hint.name;
                else
                    failSetup(err);
            } else if (isR2Import) {
                if (ok)
                    ++m_r2Import.installedCount;
                else
                    ++m_r2Import.failedCount;
            } else if (ok) {
                setStatus(tr("Added and enabled %1 — ready to play!").arg(hint.name));
            } else {
                setStatus(err, true);
            }
            processDownloadQueue();
        } else if (kind == "url_mod") {
            const GameEntry *g = gameById(ctx.value("gameId").toString());
            if (!g) {
                setBusy(false);
                return;
            }
            const GameEntry targetGame = *g;
            const QString prof = ctx.value("profile").toString();
            QString err;
            ModEntry installed;
            ModEntry hint;
            hint.source = QStringLiteral("url");
            hint.sourceRef = ctx.value("url").toString();
            if (m_deployer.installFromPath(targetGame, prof, destPath, hint, &installed, &err)) {
                const DeployResult dep = m_deployer.deployProfile(targetGame, prof, m_autoPatchProton);
                refreshGame(targetGame.id);
                reloadCurrentGameState();
                if (dep.ok)
                    setStatus(tr("Added and enabled %1 — ready to play!").arg(installed.name));
                else
                    setStatus(dep.message, true);
            } else {
                setStatus(err, true);
            }
            setBusy(false);
        } else if (kind == "bundle_pull") {
            const GameEntry *g = gameById(ctx.value("gameId").toString());
            if (!g) {
                setBusy(false);
                return;
            }
            const GameEntry targetGame = *g;
            QString summary, err;
            if (PackSync::importUniversalBundle(targetGame, ctx.value("profile").toString(), destPath, m_deployer, &summary, &err)) {
                const GameModState st = m_deployer.loadState(targetGame.id);
                const DeployResult dep = m_deployer.deployProfile(targetGame, st.activeProfile, m_autoPatchProton);
                refreshGame(targetGame.id);
                reloadCurrentGameState();
                setStatus(dep.ok ? summary : dep.message, !dep.ok);
            } else {
                setStatus(err, true);
            }
            setBusy(false);
        }
    });

    connect(&m_store, &StoreClient::downloadError, this, [this](const QString &, const QString &message, const QVariantMap &ctx) {
        const QString text = tr("Download failed: %1").arg(message);
        if (ctx.value("kind").toString() == "store_pkg")
            m_downloading = false;
        if (ctx.value("isSetup").toBool())
            failSetup(text);
        else if (ctx.value("isR2Import").toBool())
            ++m_r2Import.failedCount;
        else
            setStatus(text, true);
        if (ctx.value("kind").toString() == "store_pkg")
            processDownloadQueue();
        else
            setBusy(false);
    });

    connect(&m_packSync, &PackSync::lanShareChanged, this, &Backend::syncChanged);
    connect(&m_packSync, &PackSync::lanPeerDownloaded, this, [this](const QString &peer) {
        setStatus(tr("LAN pack downloaded by %1").arg(peer));
    });

    m_nexusSearchTimer.setSingleShot(true);
    m_nexusSearchTimer.setInterval(350);
    connect(&m_nexusSearchTimer, &QTimer::timeout, this, [this]() {
        if (m_storeSource == "nexus")
            refreshStore(true);
    });

    if (autoDiscover)
        rescanGames();
}

void Backend::loadSettings() {
    QFile f(m_settingsPath);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    m_autoPatchProton = obj.value("autoPatchProton").toBool(true);
    m_nexusApiKey = obj.value("nexusApiKey").toString();
}

void Backend::saveSettings() const {
    QDir().mkpath(QFileInfo(m_settingsPath).absolutePath());
    QSaveFile out(m_settingsPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly))
        return;
    const QJsonObject obj = {
        {"autoPatchProton", m_autoPatchProton},
        {"nexusApiKey", m_nexusApiKey},
    };
    out.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    out.commit();
}

QList<GameEntry> Backend::filteredGames() const {
    const QString needle = m_gameFilter.trimmed().toLower();
    QList<GameEntry> out;
    for (const GameEntry &g : m_allGames) {
        if (!needle.isEmpty()) {
            const bool match = g.title.toLower().contains(needle)
                               || g.source.toLower().contains(needle)
                               || g.modHubLabel.toLower().contains(needle)
                               || g.loaderType.toLower().contains(needle);
            if (!match)
                continue;
        }
        out.append(g);
    }
    // Always order moddable games first (with 1-click/installed mods at the top), then other games.
    std::stable_sort(out.begin(), out.end(), [](const GameEntry &a, const GameEntry &b) {
        if (a.modsAvailable != b.modsAvailable)
            return a.modsAvailable;
        const bool aHas1Click = !a.thunderstoreSlug.isEmpty() || a.enabledModCount > 0;
        const bool bHas1Click = !b.thunderstoreSlug.isEmpty() || b.enabledModCount > 0;
        if (a.modsAvailable && aHas1Click != bHas1Click)
            return aHas1Click;
        return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
    });
    return out;
}

const GameEntry *Backend::selectedGame() const {
    const QList<GameEntry> list = filteredGames();
    if (m_selectedGameIndex < 0 || m_selectedGameIndex >= list.size())
        return nullptr;
    const QString id = list[m_selectedGameIndex].id;
    for (const GameEntry &g : m_allGames) {
        if (g.id == id)
            return &g;
    }
    return nullptr;
}

const GameEntry *Backend::gameById(const QString &gameId) const {
    for (const GameEntry &g : m_allGames) {
        if (g.id == gameId)
            return &g;
    }
    return nullptr;
}

// The list sorts games with mods first, so installing one moves rows: find the game again by id.
void Backend::selectRow(const QString &gameId) {
    const QList<GameEntry> list = filteredGames();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].id == gameId) {
            m_selectedGameIndex = i;
            return;
        }
    }
}

void Backend::refreshGame(const QString &gameId) {
    const QString selected = selectedGameId();
    for (GameEntry &entry : m_allGames) {
        if (entry.id == gameId)
            applyState(&entry, m_deployer.loadState(gameId));
    }
    selectRow(selected);
}

// A slow reply for a game the user has since left must not fill this game's mod list.
bool Backend::isShown(const QString &source, const QString &community) const {
    const GameEntry *g = selectedGame();
    const QString shown = !g ? QString() : source == "nexus" ? g->nexusDomain : g->thunderstoreSlug;
    return source == m_storeSource && community.compare(shown, Qt::CaseInsensitive) == 0;
}

QVariantList Backend::games() const {
    QVariantList out;
    for (const GameEntry &g : filteredGames())
        out.append(g.toVariantMap());
    return out;
}

QVariantList Backend::moddableGames() const {
    QVariantList out;
    for (const GameEntry &g : filteredGames()) {
        if (g.modsAvailable)
            out.append(g.toVariantMap());
    }
    return out;
}

QVariantList Backend::otherGames() const {
    QVariantList out;
    for (const GameEntry &g : filteredGames()) {
        if (!g.modsAvailable)
            out.append(g.toVariantMap());
    }
    return out;
}

QString Backend::selectedGameId() const {
    const GameEntry *g = selectedGame();
    return g ? g->id : QString();
}

void Backend::selectGameById(const QString &gameId) {
    const QList<GameEntry> list = filteredGames();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].id == gameId) {
            setSelectedGameIndex(i);
            return;
        }
    }
}

void Backend::selectAdjacentGame(int delta) {
    const QList<GameEntry> list = filteredGames();
    if (list.isEmpty())
        return;
    setSelectedGameIndex(std::clamp(m_selectedGameIndex + delta, 0, static_cast<int>(list.size()) - 1));
}

QVariantMap Backend::currentGame() const {
    if (const GameEntry *g = selectedGame())
        return g->toVariantMap();
    return {};
}

QVariantList Backend::profiles() const {
    QVariantList out;
    for (const ProfileEntry &p : m_currentState.profiles) {
        int enabled = 0;
        for (const ModEntry &m : p.mods) {
            if (m.enabled)
                ++enabled;
        }
        out.append(QVariantMap{
            {"name", p.name},
            {"isVanilla", p.isVanilla},
            {"modCount", p.mods.size()},
            {"enabledCount", enabled},
            {"isActive", p.name == m_currentState.activeProfile},
            {"isDeployed", p.name == m_currentState.deployedProfile},
        });
    }
    return out;
}

QString Backend::activeProfile() const {
    return m_currentState.activeProfile;
}

QString Backend::deployedProfile() const {
    return m_currentState.deployedProfile;
}

bool Backend::needsDeploy() const {
    return m_currentState.needsDeploy();
}

bool Backend::profileHasLoader(const ProfileEntry &profile) {
    return std::any_of(profile.mods.cbegin(), profile.mods.cend(), [](const ModEntry &m) {
        return m.enabled && !StoreClient::loaderFamily(m.id).isEmpty();
    });
}

bool Backend::modSetupReady() const {
    const GameEntry *g = selectedGame();
    if (!g || !g->modsAvailable)
        return true;

    const bool vanilla = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0;
    const bool protonOk = vanilla || !m_protonReport.prefixExists || m_protonReport.effectiveOverrides.isEmpty()
                          || m_protonReport.prefixPatched || m_protonReport.steamLaunchWired;
    auto hasLoaderInProfile = [&]() {
        return std::any_of(m_currentState.profiles.cbegin(), m_currentState.profiles.cend(), [&](const ProfileEntry &p) {
            return (vanilla || p.name == m_currentState.activeProfile) && profileHasLoader(p);
        });
    };

    if (g->loaderType == "BepInEx" || g->loaderType == "Lovely") {
        // While mods are paused, any pack that has the loader counts.
        const bool winBepOnDisk = QFileInfo(g->installPath + "/winhttp.dll").isFile()
                                  && QDir(g->installPath + "/BepInEx/core").exists();
        const bool linuxBepOnDisk = QFileInfo(g->installPath + "/libdoorstop.so").isFile()
                                    && QFileInfo(g->installPath + "/run_bepinex.sh").isFile()
                                    && QDir(g->installPath + "/BepInEx/core").exists();
        const bool installed = hasLoaderInProfile()
                               || (g->loaderType == "BepInEx" && (winBepOnDisk || linuxBepOnDisk));
        // A loader that Proton ignores is not set up.
        return installed && protonOk;
    }

    if (g->loaderType == "UE4SS") {
        const QString win64 = Deployer::findUnrealWin64Dir(g->installPath);
        const bool onDisk = !win64.isEmpty()
                            && QFileInfo(g->installPath + "/" + win64 + "/dwmapi.dll").isFile()
                            && QFileInfo(g->installPath + "/" + win64 + "/ue4ss/UE4SS.dll").isFile();
        return (hasLoaderInProfile() || onDisk) && protonOk;
    }

    // If a loader (like UE4SS on an UnrealPak game) is installed, Proton still must be wired.
    if (hasLoaderInProfile() && !protonOk)
        return false;

    if (m_currentState.setupCompleted)
        return true;
    if (g->loaderType == "UnrealPak") {
        const QString paks = Deployer::findUnrealPaksDir(g->installPath);
        return !paks.isEmpty() && QDir(g->installPath + "/" + paks + "/~mods").exists();
    }
    return false;
}

QString Backend::modSetupSummary() const {
    const GameEntry *g = selectedGame();
    if (!g)
        return {};
    if (g->loaderType == "Lovely")
        return tr("Installs Lovely + Steamodded, wires Proton, and links your Mods folder in one click.");
    if (!g->thunderstoreSlug.isEmpty())
        return tr("Automatically installs this game's required mod loader & dependencies and sets up Proton in one click.");
    if (g->loaderType == "BepInEx") {
        if (GameDiscovery::inspectUnity(g->installPath).nativeLinux)
            return tr("Installs native Linux BepInEx so mods load directly on Linux without switching to Proton.");
        return tr("Installs the BepInEx version this game needs and configures Proton so mods load automatically.");
    }
    if (g->loaderType == "UnrealPak" || g->loaderType == "UE4SS")
        return tr("Creates the folder Unreal loads .pak mods from, so downloaded mods work when you drop them here.");
    if (g->loaderType == "REDengine")
        return tr("Creates the game's mods folder, so downloaded mods work when you drop them here.");
    return tr("This game has no standard mod loader. Modbox links the mods you drop here straight into the game folder.");
}

bool Backend::isNewerVersion(const QString &installedVer, const QString &latestVer) {
    QString a = installedVer.trimmed();
    QString b = latestVer.trimmed();
    if (a.startsWith('v', Qt::CaseInsensitive))
        a.remove(0, 1);
    if (b.startsWith('v', Qt::CaseInsensitive))
        b.remove(0, 1);
    if (b.isEmpty() || a.compare(b, Qt::CaseInsensitive) == 0)
        return false;
    if (a.isEmpty())
        return true;
    const QStringList pa = a.split('.');
    const QStringList pb = b.split('.');
    const qsizetype n = std::max(pa.size(), pb.size());
    for (qsizetype i = 0; i < n; ++i) {
        const QString sa = i < pa.size() ? pa[i] : QStringLiteral("0");
        const QString sb = i < pb.size() ? pb[i] : QStringLiteral("0");
        bool okA = false, okB = false;
        const long long na = sa.toLongLong(&okA);
        const long long nb = sb.toLongLong(&okB);
        if (okA && okB) {
            if (na != nb)
                return nb > na;
        } else if (sa != sb) {
            return sb > sa;
        }
    }
    return false;
}

void Backend::loadCachedUpdateCatalog(const GameEntry *game) {
    const QString slug = game ? game->thunderstoreSlug.trimmed().toLower() : QString();
    if (slug.isEmpty()) {
        m_updateCatalog.clear();
        m_updateCatalogSlug.clear();
        return;
    }
    if (slug == m_updateCatalogSlug && !m_updateCatalog.isEmpty())
        return;
    m_updateCatalog.clear();
    m_updateCatalogSlug = slug;
    QFile cached(m_deployer.dataRoot() + "/cache/thunderstore-" + slug + ".json");
    if (!cached.open(QIODevice::ReadOnly))
        return;
    const QList<StorePackage> pkgs = StoreClient::parseThunderstoreCatalog(cached.readAll());
    for (const StorePackage &pkg : pkgs)
        m_updateCatalog.insert(pkg.fullName.toLower(), pkg);
}

QStringList Backend::enabledDependentsOf(const ProfileEntry &profile, const QString &modId) const {
    QStringList dependents;
    for (const ModEntry &other : profile.mods) {
        if (!other.enabled || other.id.compare(modId, Qt::CaseInsensitive) == 0)
            continue;
        for (const QString &dep : other.dependencies) {
            const QString depId = StoreClient::stripVersionFromDepString(dep);
            if (depId.compare(modId, Qt::CaseInsensitive) == 0) {
                dependents << other.name;
                break;
            }
        }
    }
    return dependents;
}

int Backend::outdatedModCount() const {
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!p || p->isVanilla || m_updateCatalog.isEmpty())
        return 0;
    int count = 0;
    for (const ModEntry &m : p->mods) {
        const auto it = m_updateCatalog.constFind(m.id.toLower());
        if (it != m_updateCatalog.cend() && isNewerVersion(m.version, it->latestVersion))
            ++count;
    }
    return count;
}

QVariantList Backend::mods() const {
    QVariantList out;
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!p)
        return out;
    QList<ModEntry> sorted = p->mods;
    std::sort(sorted.begin(), sorted.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });
    QHash<QString, QString> nameById;
    for (const ModEntry &m : sorted)
        nameById.insert(m.id, m.name);
    auto friendlyKind = [](const QString &k) {
        if (k == "unreal_pak") return QStringLiteral("Unreal .pak");
        if (k == "bepinex") return QStringLiteral("BepInEx");
        if (k == "ue4ss") return QStringLiteral("UE4SS");
        if (k == "asi_dll") return QStringLiteral("DLL / ASI");
        if (k == "recomp") return QStringLiteral("Recomp");
        if (k == "lovely") return QStringLiteral("Lovely");
        if (k == "switch_mod") return QStringLiteral("Switch Mod");
        return QStringLiteral("Game Root");
    };
    for (const ModEntry &m : sorted) {
        QVariantMap map = m.toVariantMap();
        map.insert("kindLabel", friendlyKind(m.installKind));
        QStringList conflictNames;
        for (const QString &cid : m.conflicts) {
            const QString label = nameById.value(cid, cid);
            if (!conflictNames.contains(label))
                conflictNames << label;
        }
        map.insert("conflictSummary", conflictNames.join(", "));
        const auto it = m_updateCatalog.constFind(m.id.toLower());
        const bool hasUpdate = it != m_updateCatalog.cend() && isNewerVersion(m.version, it->latestVersion);
        map.insert("updateAvailable", hasUpdate);
        map.insert("latestVersion", hasUpdate ? it->latestVersion : m.version);
        out.append(map);
    }
    return out;
}

QVariantMap Backend::protonReport() const {
    return m_protonReport.toVariantMap();
}

QVariantList Backend::storePackages() const {
    QHash<QString, QString> installedVersionById;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods)
            installedVersionById.insert(m.id.toLower(), m.version);
    }

    const QList<StorePackage> filtered = StoreClient::filterAndSort(m_rawCatalog, m_storeQuery, m_storeSort);
    QVariantList out;
    const int limit = std::min<int>(filtered.size(), 80);
    for (int i = 0; i < limit; ++i) {
        StorePackage pkg = filtered[i];
        const auto it = installedVersionById.constFind(pkg.fullName.toLower());
        pkg.installed = (it != installedVersionById.cend());
        QVariantMap map = pkg.toVariantMap();
        map.insert("updateAvailable", pkg.installed && isNewerVersion(it.value(), pkg.latestVersion));
        out.append(map);
    }
    return out;
}

QVariantList Backend::configFields() const {
    QVariantList out;
    for (const ConfigField &f : m_configFields)
        out.append(f.toVariantMap());
    return out;
}

QString Backend::linkedCommunity() const {
    const QString slug = m_currentState.thunderstoreSlugOverride;
    for (const ThunderstoreCommunity &c : m_communities) {
        if (c.identifier.compare(slug, Qt::CaseInsensitive) == 0)
            return c.name;
    }
    return slug;
}

void Backend::clearStore() {
    m_rawCatalog.clear();
    m_storeStatus.clear();
    m_storeLoading = false;
    m_storeUnavailable = false;
    m_storeUnavailableReason.clear();
    emit storeChanged();
}

void Backend::setSelectedGameIndex(int index) {
    const QList<GameEntry> list = filteredGames();
    if (list.isEmpty()) {
        if (m_selectedGameIndex != -1) {
            m_selectedGameIndex = -1;
            emit selectionChanged();
        }
        return;
    }
    const int clamped = std::clamp(index, 0, static_cast<int>(list.size()) - 1);
    if (m_selectedGameIndex == clamped)
        return;
    m_selectedGameIndex = clamped;
    reloadCurrentGameState();
    emit selectionChanged();
}

void Backend::setGameFilter(const QString &filter) {
    if (m_gameFilter == filter)
        return;
    m_gameFilter = filter;
    const QList<GameEntry> list = filteredGames();
    m_selectedGameIndex = list.isEmpty() ? -1 : 0;
    reloadCurrentGameState();
    emit gamesChanged();
    emit selectionChanged();
}

void Backend::setStoreSource(const QString &source) {
    if (m_storeSource == source)
        return;
    m_storeSource = source;
    clearStore();
}

void Backend::setStoreQuery(const QString &query) {
    if (m_storeQuery == query)
        return;
    m_storeQuery = query;
    emit storeChanged();
    if (m_storeSource == "nexus") {
        const GameEntry *g = selectedGame();
        if (g && !g->nexusDomain.isEmpty())
            m_nexusSearchTimer.start();
    }
}

void Backend::setStoreSort(const QString &sort) {
    if (m_storeSort == sort)
        return;
    m_storeSort = sort;
    emit storeChanged();
    if (m_storeSource == "nexus") {
        const GameEntry *g = selectedGame();
        if (g && !g->nexusDomain.isEmpty())
            refreshStore(true);
    }
}

QStringList Backend::configFiles() const {
    QStringList names;
    names.reserve(m_configFiles.size());
    for (const QString &path : m_configFiles)
        names << QFileInfo(path).fileName();
    return names;
}

void Backend::setSelectedConfigIndex(int index) {
    if (m_configFiles.isEmpty()) {
        m_selectedConfigIndex = 0;
        m_configFields.clear();
        emit configChanged();
        return;
    }
    m_selectedConfigIndex = std::clamp(index, 0, static_cast<int>(m_configFiles.size()) - 1);
    m_configFields = ConfigEditor::parseConfigFile(m_configFiles[m_selectedConfigIndex]);
    emit configChanged();
}

void Backend::setAutoPatchProton(bool enabled) {
    if (m_autoPatchProton == enabled)
        return;
    m_autoPatchProton = enabled;
    saveSettings();
    emit settingsChanged();
}

void Backend::setNexusApiKey(const QString &key) {
    if (m_nexusApiKey == key)
        return;
    m_nexusApiKey = key;
    saveSettings();
    emit settingsChanged();
}

void Backend::setStatus(const QString &message, bool isError) {
    m_statusMessage = message;
    m_statusError = isError;
    emit statusChanged();
}

void Backend::setBusy(bool busy) {
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit statusChanged();
}

void Backend::clearStatus() {
    m_statusMessage.clear();
    m_statusError = false;
    emit statusChanged();
}

void Backend::applyState(GameEntry *g, const GameModState &st) {
    g->activeProfile = st.activeProfile;
    g->deployedProfile = st.deployedProfile;
    if (!st.thunderstoreSlugOverride.isEmpty()) {
        g->thunderstoreSlug = st.thunderstoreSlugOverride;
        g->modsAvailable = true;
        g->modHubLabel = g->nexusDomain.isEmpty() ? QStringLiteral("1-click mods") : QStringLiteral("1-click mods + Nexus");
    }
    if (!st.nexusDomainOverride.isEmpty()) {
        g->nexusDomain = st.nexusDomainOverride;
        g->modsAvailable = true;
        if (g->thunderstoreSlug.isEmpty())
            g->modHubLabel = QStringLiteral("Nexus Mods");
    }
    if (!st.loaderTypeOverride.isEmpty())
        g->loaderType = st.loaderTypeOverride;
    if (!st.customLaunchCommand.isEmpty())
        g->customLaunchCommand = st.customLaunchCommand;
    if (const ProfileEntry *p = st.findProfile(st.activeProfile)) {
        g->totalModCount = p->mods.size();
        g->enabledModCount = 0;
        g->conflictCount = 0;
        for (const ModEntry &m : p->mods) {
            if (m.enabled)
                ++g->enabledModCount;
            if (!m.conflicts.isEmpty())
                ++g->conflictCount;
        }
        if (g->totalModCount > 0)
            g->modsAvailable = true;
    }
}

void Backend::rescanGames() {
    const QString prevId = selectedGame() ? selectedGame()->id : QString();
    m_allGames = GameDiscovery::discoverAll(m_paths);

    for (GameEntry &g : m_allGames)
        applyState(&g, m_deployer.loadState(g.id));

    m_selectedGameIndex = filteredGames().isEmpty() ? -1 : 0;
    selectRow(prevId);

    reloadCurrentGameState();
    emit gamesChanged();
    emit selectionChanged();
}

void Backend::reloadCurrentGameState() {
    const GameEntry *g = selectedGame();
    // However the selection moved, one game's mods and search must never show under another.
    if (const QString id = g ? g->id : QString(); id != m_storeGameId) {
        m_storeGameId = id;
        m_storeQuery.clear();
        clearStore();
    }
    if (!g) {
        m_currentState = GameModState();
        m_protonReport = ProtonReport();
        m_configFiles.clear();
        m_configFields.clear();
        emit profileStateChanged();
        emit configChanged();
        emit linkedCommunityChanged();
        return;
    }

    const QString gameId = g->id;
    refreshGame(gameId);
    m_currentState = m_deployer.loadState(gameId);
    const ProfileEntry *active = m_currentState.findProfile(m_currentState.activeProfile);

    m_protonReport = ProtonBridge::inspect(*selectedGame(),
                                           active ? *active : ProfileEntry{},
                                           m_deployer.dataRoot());
    loadCachedUpdateCatalog(selectedGame());
    reloadConfigs();
    emit linkedCommunityChanged();
    emit gamesChanged();
    emit selectionChanged();
    emit profileStateChanged();
}

void Backend::reloadConfigs() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *active = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !active) {
        m_configFiles.clear();
        m_configFields.clear();
        emit configChanged();
        return;
    }
    m_configFiles = ConfigEditor::discoverConfigFiles(*g, *active);
    if (m_configFiles.isEmpty()) {
        m_selectedConfigIndex = 0;
        m_configFields.clear();
    } else {
        m_selectedConfigIndex = std::clamp(m_selectedConfigIndex, 0, static_cast<int>(m_configFiles.size()) - 1);
        m_configFields = ConfigEditor::parseConfigFile(m_configFiles[m_selectedConfigIndex]);
    }
    emit configChanged();
}

bool Backend::addCustomGame(const QString &title,
                            const QString &installPath,
                            const QString &loaderType,
                            const QString &thunderstoreSlug,
                            const QString &nexusDomain,
                            const QString &launchCommand) {
    const QString cleanTitle = title.trimmed();
    const QString cleanPath = QDir::cleanPath(installPath.trimmed());
    if (cleanTitle.isEmpty() || cleanPath.isEmpty()) {
        setStatus(tr("Title and folder path are required."), true);
        return false;
    }
    if (!QDir(cleanPath).exists()) {
        setStatus(tr("Folder does not exist: %1").arg(cleanPath), true);
        return false;
    }

    QList<GameEntry> custom = GameDiscovery::loadCustomGames(m_paths.customGamesJson);
    GameEntry g;
    g.id = GameDiscovery::makeGameId("custom", cleanTitle);
    g.title = cleanTitle;
    g.source = loaderType == "Recomp" ? QStringLiteral("Recomp") : QStringLiteral("Custom");
    g.installPath = cleanPath;
    g.loaderType = loaderType.isEmpty() ? GameDiscovery::detectLoaderType(cleanPath, cleanTitle) : loaderType;
    g.thunderstoreSlug = thunderstoreSlug.trimmed();
    g.nexusDomain = nexusDomain.trimmed();
    g.customLaunchCommand = launchCommand.trimmed();
    g.isCustom = true;
    GameDiscovery::enrichMetadata(&g);

    bool replaced = false;
    for (GameEntry &existing : custom) {
        if (existing.id == g.id) {
            existing = g;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        custom.append(g);

    if (!GameDiscovery::saveCustomGames(m_paths.customGamesJson, custom)) {
        setStatus(tr("Failed to save custom game."), true);
        return false;
    }

    rescanGames();
    const QList<GameEntry> list = filteredGames();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].id == g.id) {
            setSelectedGameIndex(i);
            break;
        }
    }
    setStatus(tr("Added %1").arg(cleanTitle));
    return true;
}

bool Backend::removeCustomGame(const QString &gameId) {
    QList<GameEntry> custom = GameDiscovery::loadCustomGames(m_paths.customGamesJson);
    QString removedTitle;
    const GameEntry *found = gameById(gameId);
    const GameEntry target = found ? *found : GameEntry{};
    const qsizetype before = custom.size();
    custom.removeIf([&](const GameEntry &g) {
        if (g.id == gameId) {
            removedTitle = g.title;
            return true;
        }
        return false;
    });
    if (custom.size() == before)
        return false;
    if (!target.id.isEmpty())
        m_deployer.undeploy(target, m_autoPatchProton);
    if (!GameDiscovery::saveCustomGames(m_paths.customGamesJson, custom)) {
        setStatus(tr("Failed to save custom game."), true);
        return false;
    }
    rescanGames();
    setStatus(tr("Removed %1").arg(removedTitle));
    return true;
}

void Backend::updateGameSettings(const QString &thunderstoreSlug,
                                 const QString &nexusDomain,
                                 const QString &loaderType,
                                 const QString &launchCommand) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const QString title = g->title;
    GameModState st = m_deployer.loadState(g->id);
    // The fields start out showing what Modbox matched; only a change is an override.
    if (thunderstoreSlug.trimmed() != g->thunderstoreSlug)
        st.thunderstoreSlugOverride = thunderstoreSlug.trimmed();
    if (nexusDomain.trimmed() != g->nexusDomain)
        st.nexusDomainOverride = nexusDomain.trimmed();
    if (!loaderType.trimmed().isEmpty())
        st.loaderTypeOverride = loaderType.trimmed();
    st.customLaunchCommand = launchCommand.trimmed();
    m_deployer.saveState(st);
    clearStore();
    rescanGames(); // Clearing an override brings back what Modbox matched by itself
    setStatus(tr("Saved game settings for %1").arg(title));
}

void Backend::selectProfile(const QString &name) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString err;
    if (!m_deployer.setActiveProfile(g->id, name, &err)) {
        setStatus(err, true);
        return;
    }
    // Automatically apply the selected profile so users never have to remember a separate Deploy click.
    const DeployResult res = m_deployer.deployProfile(*g, name, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok)
        setStatus(res.message, true);
    else if (name.compare("Vanilla", Qt::CaseInsensitive) == 0)
        setStatus(tr("Switched to Original (no mods)."));
    else
        setStatus(tr("Switched to %1 — ready to play.").arg(name == "Default" ? tr("Modded") : name));
}

bool Backend::createProfile(const QString &name, bool cloneCurrent) {
    const GameEntry *g = selectedGame();
    if (!g)
        return false;
    QString err;
    const QString cloneFrom = cloneCurrent ? m_currentState.activeProfile : QString();
    if (!m_deployer.createProfile(g->id, name, cloneFrom, &err)) {
        setStatus(err, true);
        return false;
    }
    reloadCurrentGameState();
    setStatus(tr("Created profile %1").arg(name));
    return true;
}

void Backend::deleteProfile(const QString &name) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    QString err;
    if (!m_deployer.deleteProfile(game.id, name, &err)) {
        setStatus(err, true);
        return;
    }
    const GameModState st = m_deployer.loadState(game.id);
    m_deployer.deployProfile(game, st.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(tr("Deleted profile %1").arg(name));
}

void Backend::toggleMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return;
    const GameEntry game = *g;
    for (const ModEntry &m : p->mods) {
        if (m.id == modId) {
            const QString modName = m.name;
            const QString profName = p->name;
            const bool nextEnabled = !m.enabled;
            const QStringList dependents = nextEnabled ? QStringList() : enabledDependentsOf(*p, modId);
            QString err;
            if (!m_deployer.setModEnabled(game.id, profName, modId, nextEnabled, &err)) {
                setStatus(err, true);
                return;
            }
            m_deployer.deployProfile(game, profName, m_autoPatchProton);
            reloadCurrentGameState();
            if (!nextEnabled && !dependents.isEmpty())
                setStatus(tr("Turned off %1 — note: %2 depends on it.").arg(modName, dependents.join(", ")));
            else
                setStatus(nextEnabled ? tr("Turned on %1").arg(modName) : tr("Turned off %1").arg(modName));
            return;
        }
    }
}

void Backend::moveMod(const QString &modId, int delta) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    QString err;
    if (!m_deployer.moveModPriority(game.id, m_currentState.activeProfile, modId, delta, &err)) {
        setStatus(err, true);
        return;
    }
    m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
}

void Backend::removeMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    QString removedName = modId;
    QStringList dependents;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods) {
            if (m.id == modId)
                removedName = m.name;
        }
        dependents = enabledDependentsOf(*p, modId);
    }
    QString err;
    if (!m_deployer.removeMod(game.id, m_currentState.activeProfile, modId, &err)) {
        setStatus(err, true);
        return;
    }
    m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    emit storeChanged();
    if (!dependents.isEmpty())
        setStatus(tr("Removed %1 — note: %2 depends on it.").arg(removedName, dependents.join(", ")));
    else
        setStatus(tr("Removed mod"));
}

void Backend::installLocalMod(const QString &localPathOrUrl) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    QString input = localPathOrUrl.trimmed();
    if (input.isEmpty())
        return;
    if (input.startsWith("file://"))
        input = QUrl(input).toLocalFile();

    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }

    if (input.startsWith("http://") || input.startsWith("https://")) {
        setBusy(true);
        setStatus(tr("Downloading mod..."));
        const QString fileName = QFileInfo(QUrl(input).path()).fileName();
        const QString dest = m_deployer.dataRoot() + "/downloads/" + (fileName.isEmpty() ? QStringLiteral("download.zip") : fileName);
        m_store.downloadToFile(input, dest, {{"kind", "url_mod"}, {"url", input}, {"gameId", game.id}, {"profile", m_currentState.activeProfile}});
        return;
    }

    ModEntry installed;
    QString err;
    if (!m_deployer.installFromPath(game, m_currentState.activeProfile, input, ModEntry{}, &installed, &err)) {
        setStatus(err, true);
        return;
    }
    const DeployResult dep = m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (dep.ok)
        setStatus(tr("Added and enabled %1 — ready to play!").arg(installed.name));
    else
        setStatus(dep.message, true);
}

void Backend::deployActiveProfile() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    const DeployResult res = m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(res.message, !res.ok);
}

void Backend::undeployCurrentGame() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    const DeployResult res = m_deployer.undeploy(game, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(res.message, !res.ok);
}

void Backend::launchCurrentGame() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    const DeployResult res = m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok) {
        setStatus(res.message, true);
        return;
    }

    if (!game.customLaunchCommand.isEmpty()) {
#ifdef Q_OS_WIN
        QProcess::startDetached("cmd.exe", {"/C", game.customLaunchCommand}, game.installPath);
#else
        QProcess::startDetached("/bin/sh", {"-c", game.customLaunchCommand}, game.installPath);
#endif
        setStatus(tr("Launching %1...").arg(game.title));
    } else if (!game.isProton && m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) != 0
               && QFileInfo::exists(game.installPath + "/run_bepinex.sh")) {
        QProcess proc;
        proc.setProgram("/bin/sh");
        proc.setArguments({"./run_bepinex.sh"});
        proc.setWorkingDirectory(game.installPath);
        if (!game.appId.isEmpty()) {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("SteamAppId", game.appId);
            env.insert("SteamGameId", game.appId);
            proc.setProcessEnvironment(env);
        }
        proc.startDetached();
        setStatus(tr("Launching %1 with native Linux BepInEx...").arg(game.title));
    } else if (!game.appId.isEmpty() && game.source == "Steam") {
#if defined(Q_OS_LINUX)
        if (!QStandardPaths::findExecutable("steam").isEmpty())
            QProcess::startDetached("steam", {"-applaunch", game.appId});
        else
            QDesktopServices::openUrl(QUrl(QStringLiteral("steam://rungameid/%1").arg(game.appId)));
#else
        QDesktopServices::openUrl(QUrl(QStringLiteral("steam://rungameid/%1").arg(game.appId)));
#endif
        setStatus(tr("Launching %1 via Steam...").arg(game.title));
    } else {
        setStatus(tr("Mods applied for %1 — start the game from your launcher.").arg(game.title));
    }
}

void Backend::launchOriginalGame() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    m_deployer.setActiveProfile(g->id, QStringLiteral("Vanilla"));
    reloadCurrentGameState(); // launchCurrentGame deploys the profile held in memory
    launchCurrentGame();
}

void Backend::refreshStore(bool forceRefresh) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    m_storeLoading = true;
    m_storeUnavailable = false;
    m_storeUnavailableReason.clear();
    m_storeStatus = tr("Loading catalog...");
    emit storeChanged();
    if (m_storeSource == "nexus")
        m_store.fetchNexusCatalog(g->nexusDomain, m_storeQuery, m_storeSort, m_nexusApiKey);
    else
        m_store.fetchThunderstoreCatalog(g->thunderstoreSlug, forceRefresh);
}

void Backend::loadThunderstoreCommunities() {
    if (!m_communities.isEmpty())
        return;
    m_rematchGames = !QFileInfo::exists(m_deployer.dataRoot() + "/cache/thunderstore-communities.json");
    m_store.fetchThunderstoreCommunities(false);
}

void Backend::unlinkThunderstore() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const QString title = g->title;
    const QString community = linkedCommunity();
    GameModState st = m_deployer.loadState(g->id);
    st.thunderstoreSlugOverride.clear();
    m_deployer.saveState(st);
    clearStore();
    rescanGames();
    setStatus(tr("%1 is no longer linked to %2.").arg(title, community));
}

void Backend::openGameFolder() {
    const GameEntry *g = selectedGame();
    if (!g || g->installPath.isEmpty())
        return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(g->installPath));
}

void Backend::openNexusPage() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const QString url = !g->nexusDomain.isEmpty()
                            ? QStringLiteral("https://www.nexusmods.com/%1").arg(g->nexusDomain)
                            : QStringLiteral("https://www.nexusmods.com/search/?gsearch=%1&gsearchtype=games")
                                  .arg(QString::fromUtf8(QUrl::toPercentEncoding(g->title)));
    QDesktopServices::openUrl(QUrl(url));
}

void Backend::openNexusApiKeysPage() {
    QDesktopServices::openUrl(QUrl("https://next.nexusmods.com/settings/api-keys"));
}

void Backend::openSteamWorkshop() {
    const GameEntry *g = selectedGame();
    if (!g || g->appId.isEmpty())
        return;
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://steamcommunity.com/app/%1/workshop/").arg(g->appId)));
}

void Backend::handleNxmLink(const QString &nxmUrl) {
    // Format: nxm://<domain>/mods/<modId>/files/<fileId>?key=...&expires=...
    const QUrl u(nxmUrl.trimmed());
    if (u.scheme().compare("nxm", Qt::CaseInsensitive) != 0)
        return;

    const QString domain = u.host().toLower();
    static const QRegularExpression pathRe(QStringLiteral("^/mods/(\\d+)/files/(\\d+)"));
    const QRegularExpressionMatch m = pathRe.match(u.path());
    if (!m.hasMatch()) {
        setStatus(tr("Unrecognized nxm:// link format."), true);
        return;
    }
    const QString modId = m.captured(1);
    const QString fileId = m.captured(2);

    // Auto-select matching game if installed.
    const QList<GameEntry> list = filteredGames();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].nexusDomain.compare(domain, Qt::CaseInsensitive) == 0) {
            setSelectedGameIndex(i);
            break;
        }
    }

    if (m_nexusApiKey.trimmed().isEmpty()) {
        setStatus(tr("Add your Nexus Mods API key in Share & Settings to download nxm:// links automatically."), true);
        return;
    }

    const QUrlQuery q(u);
    QUrl apiUrl(QStringLiteral("https://api.nexusmods.com/v1/games/%1/mods/%2/files/%3/download_link.json")
                    .arg(domain, modId, fileId));
    QUrlQuery apiQuery;
    if (q.hasQueryItem("key"))
        apiQuery.addQueryItem("key", q.queryItemValue("key"));
    if (q.hasQueryItem("expires"))
        apiQuery.addQueryItem("expires", q.queryItemValue("expires"));
    apiUrl.setQuery(apiQuery);

    setBusy(true);
    setStatus(tr("Resolving Nexus Mods download link..."));
    QNetworkRequest req(apiUrl);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setRawHeader("apikey", m_nexusApiKey.trimmed().toUtf8());
    req.setTransferTimeout(15000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, domain, modId, fileId, locker, gameId = selectedGameId(), profile = m_currentState.activeProfile]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            setBusy(false);
            setStatus(tr("Nexus download link failed: %1").arg(reply->errorString()), true);
            return;
        }
        const QJsonArray arr = QJsonDocument::fromJson(reply->readAll()).array();
        if (arr.isEmpty()) {
            setBusy(false);
            setStatus(tr("Nexus returned no download mirrors for this file."), true);
            return;
        }
        const QString dlUrl = arr.first().toObject().value("URI").toString();
        const QString dest = m_deployer.dataRoot() + "/downloads/nexus-" + domain + "-" + modId + "-" + fileId + ".zip";
        setStatus(tr("Downloading Nexus mod #%1...").arg(modId));
        m_store.downloadToFile(dlUrl, dest, {{"kind", "url_mod"}, {"url", dlUrl}, {"gameId", gameId}, {"profile", profile}});
    });
}

void Backend::handleDroppedUrls(const QList<QUrl> &urls) {
    const GameEntry *g = selectedGame();
    if (!g || urls.isEmpty())
        return;
    const GameEntry game = *g;

    // If user drops a mod while on Vanilla, automatically switch to Default so it just works!
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }

    int installedCount = 0;
    QString lastName;
    for (const QUrl &u : urls) {
        const QString path = u.isLocalFile() ? u.toLocalFile() : u.toString();
        if (path.endsWith(".modbox.zip", Qt::CaseInsensitive) || path.endsWith(".modbox.json", Qt::CaseInsensitive)
            || path.endsWith(".r2z", Qt::CaseInsensitive)) {
            importUniversalPack(path);
            return;
        }
        ModEntry installed;
        QString err;
        if (m_deployer.installFromPath(game, m_currentState.activeProfile, path, ModEntry{}, &installed, &err)) {
            ++installedCount;
            lastName = installed.name;
        } else {
            setStatus(err, true);
            return;
        }
    }
    if (installedCount > 0) {
        const DeployResult dep = m_deployer.deployProfile(game, m_currentState.activeProfile, m_autoPatchProton);
        reloadCurrentGameState();
        if (!dep.ok) {
            setStatus(dep.message, true);
            return;
        }
    } else {
        reloadCurrentGameState();
    }
    if (installedCount == 1)
        setStatus(tr("Added and enabled %1 — ready to play!").arg(lastName));
    else if (installedCount > 1)
        setStatus(tr("Added and enabled %1 mods — ready to play!").arg(installedCount));
}

void Backend::runOneClickSetup() {
    const GameEntry *g = selectedGame();
    if (!g || m_busy || !m_setup.gameId.isEmpty())
        return;
    // Never put a mod loader into an online game: anti-cheat bans for it.
    if (!g->modsAvailable) {
        setStatus(tr("%1 has no mod support Modbox can set up.").arg(g->title), true);
        return;
    }
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(g->id, QStringLiteral("Default"));
        reloadCurrentGameState();
        g = selectedGame();
    }

    m_setup = {g->id, m_currentState.activeProfile, {}, {}};
    setBusy(true);

    const UnityBuild unity = GameDiscovery::inspectUnity(g->installPath);
    if ((g->loaderType == "UnrealPak" || g->loaderType == "UE4SS")
        && Deployer::findUnrealPaksDir(g->installPath).isEmpty()) {
        failSetup(tr("Couldn't find the Paks folder in %1, so there is nowhere to put mods.").arg(g->installPath));
        return;
    }

    if (!g->thunderstoreSlug.isEmpty()) {
        setStatus(tr("Checking required mod loaders for %1...").arg(g->title));
        m_setup.catalogSlug = g->thunderstoreSlug;
        m_store.fetchThunderstoreCatalog(g->thunderstoreSlug, false);
    } else if (g->loaderType == "BepInEx") {
        const StorePackage loader = StoreClient::bepInExFor(unity);
        if (loader.fullName.isEmpty())
            failSetup(tr("Modbox has no mod loader that fits this version of %1.").arg(g->title));
        else
            installSetupPackages({loader});
    } else {
        finishSetup();
    }
}

void Backend::installSetupPackages(const QList<StorePackage> &packages) {
    const GameEntry *g = gameById(m_setup.gameId);
    if (!g) {
        failSetup(tr("That game is no longer in the list."));
        return;
    }
    const UnityBuild unity = GameDiscovery::inspectUnity(g->installPath);
    for (const StorePackage &pkg : packages) {
        const QString family = StoreClient::loaderFamily(pkg.fullName);
        if (!family.isEmpty() && !StoreClient::isSupportedLoader(family)) {
            failSetup(tr("%1 mods need %2, which Modbox can't install yet.").arg(g->title, pkg.name));
            return;
        }
    }

    const GameModState state = m_deployer.loadState(g->id);
    const ProfileEntry *profile = state.findProfile(m_setup.profile);
    for (const StorePackage &listed : packages) {
        StorePackage pkg = StoreClient::installable(listed);
        if (unity.isUnity && unity.nativeLinux && StoreClient::loaderFamily(pkg.fullName) == "bepinex"
            && !pkg.downloadUrl.contains("linux", Qt::CaseInsensitive)) {
            const StorePackage linuxBep = StoreClient::bepInExFor(unity);
            if (!linuxBep.fullName.isEmpty()) {
                StorePackage swapped = linuxBep;
                swapped.fullName = pkg.fullName;
                pkg = swapped;
            }
        }
        const ModEntry *have = nullptr;
        if (profile) {
            for (const ModEntry &m : profile->mods) {
                if (m.id.compare(pkg.fullName, Qt::CaseInsensitive) == 0)
                    have = &m;
            }
        }
        if (have && !have->enabled)
            m_deployer.setModEnabled(g->id, m_setup.profile, have->id, true);
        if (have && have->version == pkg.latestVersion && QDir(have->stagingPath).exists())
            m_setup.installed << pkg.name;
        else
            m_downloadQueue.append({*g, m_setup.profile, pkg, true});
    }
    processDownloadQueue();
}

void Backend::failSetup(const QString &message) {
    m_downloadQueue.removeIf([](const QueuedDownload &job) { return job.isSetup; });
    m_setup = {};
    setBusy(m_downloading || !m_downloadQueue.isEmpty());
    setStatus(message, true);
}

void Backend::finishSetup() {
    const SetupRun run = m_setup;
    const GameEntry *found = gameById(run.gameId);
    if (!found) {
        failSetup(tr("That game is no longer in the list."));
        return;
    }
    const GameEntry game = *found;
    const bool unreal = game.loaderType == "UnrealPak" || game.loaderType == "UE4SS";
    if (unreal) {
        const QString paks = Deployer::findUnrealPaksDir(game.installPath);
        if (!paks.isEmpty())
            QDir().mkpath(game.installPath + "/" + paks + "/~mods");
    } else if (game.loaderType == "REDengine")
        QDir().mkpath(game.installPath + (QDir(game.installPath + "/archive/pc").exists() ? "/archive/pc/mod" : "/mods"));

    const DeployResult res = m_deployer.deployProfile(game, run.profile, true);
    if (!res.ok) {
        failSetup(res.message);
        return;
    }
    GameModState state = m_deployer.loadState(game.id);
    state.setupCompleted = true;
    m_deployer.saveState(state);

    m_setup = {};
    setBusy(false);
    refreshGame(game.id);
    reloadCurrentGameState();

    const ProfileEntry *profile = state.findProfile(run.profile);
    const ProtonReport proton = ProtonBridge::inspect(game, profile ? *profile : ProfileEntry{}, m_deployer.dataRoot());
    const QString loaders = run.installed.join(" + ");
    if (!loaders.isEmpty() && !proton.effectiveOverrides.isEmpty() && !proton.prefixPatched && !proton.steamLaunchWired)
        setStatus(tr("%1 is installed, but Modbox can't find %2's Proton prefix. Start the game once and run setup "
                     "again, or copy the launch option from Share & Settings into your launcher.").arg(loaders, game.title), true);
    else if (!loaders.isEmpty())
        setStatus(tr("%1 is set up with %2. Add mods, then click Play with Mods.").arg(game.title, loaders));
    else if (unreal || game.loaderType == "REDengine" || game.loaderType == "Recomp")
        setStatus(tr("%1 is ready for mods! Drop any downloaded mod file onto Modbox.").arg(game.title));
    else
        setStatus(tr("%1 has no mod loader to install. Drop a mod onto Modbox and it goes into the game folder.").arg(game.title));
}

void Backend::checkModUpdates() {
    const GameEntry *g = selectedGame();
    if (!g || g->thunderstoreSlug.isEmpty())
        return;
    m_checkingUpdatesSlug = g->thunderstoreSlug;
    setStatus(tr("Checking for mod updates..."));
    m_store.fetchThunderstoreCatalog(g->thunderstoreSlug, true);
}

void Backend::updateMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const auto it = m_updateCatalog.constFind(modId.toLower());
    if (it == m_updateCatalog.cend())
        return;
    const GameEntry game = *g;
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }
    m_downloadQueue.append({game, m_currentState.activeProfile, StoreClient::installable(it.value())});
    setBusy(true);
    setStatus(tr("Updating %1 to v%2...").arg(it->name, it->latestVersion));
    processDownloadQueue();
}

void Backend::updateAllMods() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p || p->isVanilla)
        return;
    const GameEntry game = *g;
    int queued = 0;
    for (const ModEntry &m : p->mods) {
        const auto it = m_updateCatalog.constFind(m.id.toLower());
        if (it != m_updateCatalog.cend() && isNewerVersion(m.version, it->latestVersion)) {
            m_downloadQueue.append({game, m_currentState.activeProfile, StoreClient::installable(it.value()), false, false, m.enabled});
            ++queued;
        }
    }
    if (queued == 0) {
        setStatus(tr("All mods are up to date."));
        return;
    }
    setBusy(true);
    setStatus(tr("Updating %1 mod(s)...").arg(queued));
    processDownloadQueue();
}

void Backend::installNexusMod(const QString &packageUrl, const QString &fullName, const QString &modName) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }

    static const QRegularExpression urlRe(QStringLiteral("nexusmods\\.com/([^/]+)/mods/(\\d+)"),
                                          QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = urlRe.match(packageUrl);
    if (!m.hasMatch()) {
        QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
        return;
    }
    const QString domain = m.captured(1).toLower();
    const QString modId = m.captured(2);
    const QString label = modName.isEmpty() ? fullName : modName;

    if (m_nexusApiKey.trimmed().isEmpty()) {
        QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
        setStatus(tr("Opened %1 on Nexus Mods — paste your Nexus API key in Share & Settings for in-app downloads.").arg(label));
        return;
    }

    setBusy(true);
    setStatus(tr("Fetching %1 files from Nexus Mods...").arg(label));
    const QUrl filesUrl(QStringLiteral("https://api.nexusmods.com/v1/games/%1/mods/%2/files.json").arg(domain, modId));
    QNetworkRequest req(filesUrl);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setRawHeader("apikey", m_nexusApiKey.trimmed().toUtf8());
    req.setTransferTimeout(15000);

    const QString targetGameId = game.id;
    const QString targetProfile = m_currentState.activeProfile;
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, domain, modId, label, packageUrl, targetGameId, targetProfile, locker]() {
                reply->deleteLater();
                if (reply->error() != QNetworkReply::NoError) {
                    setBusy(false);
                    QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
                    setStatus(tr("Could not list files for %1 — opened on Nexus Mods instead.").arg(label), true);
                    return;
                }
                const QJsonArray files = QJsonDocument::fromJson(reply->readAll()).object().value("files").toArray();
                qint64 bestFileId = 0;
                int bestRank = -1;
                qint64 bestTs = -1;
                for (const QJsonValue &v : files) {
                    const QJsonObject f = v.toObject();
                    const qint64 fid = f.value("file_id").toVariant().toLongLong();
                    if (fid <= 0)
                        continue;
                    const QString cat = f.value("category_name").toString().toUpper();
                    const bool primary = f.value("is_primary").toBool();
                    const qint64 ts = f.value("uploaded_timestamp").toVariant().toLongLong();
                    int rank = 0;
                    if (cat == "MAIN" && primary)
                        rank = 3;
                    else if (cat == "MAIN")
                        rank = 2;
                    else if (cat != "OLD_VERSION" && cat != "ARCHIVED")
                        rank = 1;
                    if (rank > bestRank || (rank == bestRank && ts > bestTs)) {
                        bestRank = rank;
                        bestTs = ts;
                        bestFileId = fid;
                    }
                }
                if (bestFileId <= 0) {
                    setBusy(false);
                    QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
                    setStatus(tr("Opened %1 on Nexus Mods to pick a file.").arg(label));
                    return;
                }

                const QString fileIdStr = QString::number(bestFileId);
                const QUrl dlApiUrl(QStringLiteral("https://api.nexusmods.com/v1/games/%1/mods/%2/files/%3/download_link.json")
                                        .arg(domain, modId, fileIdStr));
                QNetworkRequest dlReq(dlApiUrl);
                dlReq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
                dlReq.setRawHeader("apikey", m_nexusApiKey.trimmed().toUtf8());
                dlReq.setTransferTimeout(15000);

                QNetworkReply *dlReply = m_nam.get(dlReq);
                connect(dlReply, &QNetworkReply::finished, this,
                        [this, dlReply, domain, modId, fileIdStr, label, targetGameId, targetProfile, locker]() {
                            dlReply->deleteLater();
                            const int status = dlReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                            if (status == 403) {
                                setBusy(false);
                                QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.nexusmods.com/%1/mods/%2?tab=files&file_id=%3&nmm=1")
                                                                   .arg(domain, modId, fileIdStr)));
                                setStatus(tr("Nexus Free accounts need 1 browser click — opened %1; click Slow Download to send it straight into Modbox.").arg(label));
                                return;
                            }
                            if (dlReply->error() != QNetworkReply::NoError) {
                                setBusy(false);
                                setStatus(tr("Nexus download link failed: %1").arg(dlReply->errorString()), true);
                                return;
                            }
                            const QJsonArray arr = QJsonDocument::fromJson(dlReply->readAll()).array();
                            if (arr.isEmpty()) {
                                setBusy(false);
                                setStatus(tr("Nexus returned no download mirrors for this file."), true);
                                return;
                            }
                            const QString dlUrl = arr.first().toObject().value("URI").toString();
                            const QString dest = m_deployer.dataRoot() + "/downloads/nexus-" + domain + "-" + modId + "-" + fileIdStr + ".zip";
                            setStatus(tr("Downloading %1 from Nexus Mods...").arg(label));
                            m_store.downloadToFile(dlUrl, dest, {{"kind", "url_mod"}, {"url", dlUrl}, {"gameId", targetGameId}, {"profile", targetProfile}});
                        });
            });
}

void Backend::installStorePackage(const QString &fullName) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }

    const QList<StorePackage> chain = StoreClient::resolveDependencies(m_rawCatalog, fullName);
    if (chain.isEmpty()) {
        setStatus(tr("Package not found in loaded catalog: %1").arg(fullName), true);
        return;
    }

    QSet<QString> alreadyInstalled;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods)
            alreadyInstalled.insert(m.id.toLower());
    }

    const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath);
    int queued = 0;
    for (const StorePackage &pkg : chain) {
        if (pkg.fullName.compare(fullName, Qt::CaseInsensitive) != 0
            && alreadyInstalled.contains(pkg.fullName.toLower())) {
            continue;
        }
        StorePackage resolved = StoreClient::installable(pkg);
        if (unity.isUnity && unity.nativeLinux && StoreClient::loaderFamily(resolved.fullName) == "bepinex"
            && !resolved.downloadUrl.contains("linux", Qt::CaseInsensitive)) {
            const StorePackage linuxBep = StoreClient::bepInExFor(unity);
            if (!linuxBep.fullName.isEmpty()) {
                StorePackage swapped = linuxBep;
                swapped.fullName = resolved.fullName;
                resolved = swapped;
            }
        }
        m_downloadQueue.append({game, m_currentState.activeProfile, resolved});
        ++queued;
    }
    if (queued > 0) {
        setBusy(true);
        setStatus(tr("Queued %1 package(s) including dependencies...").arg(queued));
        processDownloadQueue();
    }
}

void Backend::processDownloadQueue() {
    if (m_downloading)
        return;
    if (m_downloadQueue.isEmpty()) {
        if (!m_setup.gameId.isEmpty() && m_setup.catalogSlug.isEmpty())
            finishSetup();
        else if (!m_r2Import.gameId.isEmpty() && m_r2Import.catalogSlug.isEmpty())
            finishR2Import();
        else
            setBusy(!m_setup.gameId.isEmpty() || !m_r2Import.gameId.isEmpty());
        return;
    }
    m_downloading = true;
    const QueuedDownload job = m_downloadQueue.takeFirst();
    const QString dest = m_deployer.dataRoot() + "/downloads/" + Deployer::sanitizeModId(job.pkg.fullName + "-" + job.pkg.latestVersion) + ".zip";
    const QVariantMap ctx = {
        {"kind", "store_pkg"},
        {"profile", job.profileName},
        {"fullName", job.pkg.fullName},
        {"name", job.pkg.name},
        {"owner", job.pkg.owner},
        {"version", job.pkg.latestVersion},
        {"description", job.pkg.description},
        {"source", job.pkg.source},
        {"dependencies", job.pkg.dependencies},
        {"gameId", job.game.id},
        {"isSetup", job.isSetup},
        {"isR2Import", job.isR2Import},
        {"enabled", job.enabled},
    };
    setStatus(tr("Downloading %1 %2...").arg(job.pkg.name, job.pkg.latestVersion));
    m_store.downloadToFile(job.pkg.downloadUrl, dest, ctx);
}

void Backend::patchProtonPrefix() {
    if (!m_protonReport.prefixExists) {
        setStatus(tr("Proton prefix user.reg not found — launch the game once first."), true);
        return;
    }
    QString err;
    if (!ProtonBridge::patchUserReg(m_protonReport.userRegPath, m_protonReport.effectiveOverrides, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Wired Proton prefix DLL overrides automatically."));
}

void Backend::unpatchProtonPrefix() {
    if (!m_protonReport.prefixExists)
        return;
    QString err;
    if (!ProtonBridge::unpatchUserReg(m_protonReport.userRegPath, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Reverted Modbox Proton prefix overrides."));
}

void Backend::addManualDllOverride(const QString &dllOverride) {
    const GameEntry *g = selectedGame();
    if (!g || dllOverride.trimmed().isEmpty())
        return;
    GameModState st = m_deployer.loadState(g->id);
    if (ProfileEntry *p = st.findProfile(st.activeProfile)) {
        if (!p->dllOverrides.contains(dllOverride.trimmed()))
            p->dllOverrides << dllOverride.trimmed();
        m_deployer.saveState(st);
        reloadCurrentGameState();
        setStatus(tr("Added DLL override %1").arg(dllOverride.trimmed()));
    }
}

void Backend::updateConfigValue(const QString &section, const QString &key, const QString &value) {
    if (m_selectedConfigIndex < 0 || m_selectedConfigIndex >= m_configFiles.size())
        return;
    QString err;
    if (!ConfigEditor::updateConfigValue(m_configFiles[m_selectedConfigIndex], section, key, value, &err)) {
        setStatus(err, true);
        return;
    }
    m_configFields = ConfigEditor::parseConfigFile(m_configFiles[m_selectedConfigIndex]);
    emit configChanged();
    setStatus(tr("Saved %1 = %2").arg(key, value));
}

void Backend::copyText(const QString &text, const QString &label) {
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(text);
    setStatus(label.isEmpty() ? tr("Copied to clipboard.") : tr("Copied %1 to clipboard.").arg(label));
}

void Backend::exportUniversalPack() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return;

    const QString outDir = m_deployer.dataRoot() + "/packs";
    const QString fileName = Deployer::sanitizeModId(g->id + "-" + p->name) + ".modbox.zip";
    const QString dest = outDir + "/" + fileName;
    QString err;
    if (!PackSync::exportUniversalBundleZip(*g, *p, m_deployer, dest, &err)) {
        setStatus(err, true);
        return;
    }
    m_lastBundlePath = dest;
    emit syncChanged();
    setStatus(tr("Exported universal pack to %1").arg(dest));
}

void Backend::importUniversalPack(const QString &bundlePathOrUrl, const QString &targetProfileName) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString input = bundlePathOrUrl.trimmed();
    if (input.isEmpty())
        return;
    if (input.startsWith("file://"))
        input = QUrl(input).toLocalFile();

    if (input.startsWith("http://") || input.startsWith("https://")) {
        setBusy(true);
        setStatus(tr("Pulling universal pack from LAN/URL..."));
        const QString dest = m_deployer.dataRoot() + "/downloads/pulled-pack.modbox.zip";
        m_store.downloadToFile(input, dest, {{"kind", "bundle_pull"}, {"profile", targetProfileName}, {"gameId", g->id}});
        return;
    }

    if (input.endsWith(".r2z", Qt::CaseInsensitive)) {
        const GameEntry game = *g;
        const QString extractDir = m_deployer.dataRoot() + "/cache/r2-import-" + QUuid::createUuid().toString(QUuid::Id128);
        QString err;
        if (!Deployer::extractArchive(input, extractDir, &err)) {
            QDir(extractDir).removeRecursively();
            setStatus(err, true);
            return;
        }
        QFile r2x(extractDir + "/export.r2x");
        if (!r2x.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QDir(extractDir).removeRecursively();
            setStatus(tr("Archive is missing export.r2x."), true);
            return;
        }
        R2ProfileImport imported;
        PackSync::parseExportR2xYaml(QString::fromUtf8(r2x.readAll()), &imported);
        imported.extractedDir = extractDir;
        startR2Import(game.id, targetProfileName, imported, extractDir);
        return;
    }

    const GameEntry game = *g;
    QString summary, err;
    if (!PackSync::importUniversalBundle(game, targetProfileName, input, m_deployer, &summary, &err)) {
        setStatus(err, true);
        return;
    }
    const GameModState st = m_deployer.loadState(game.id);
    const DeployResult dep = m_deployer.deployProfile(game, st.activeProfile, m_autoPatchProton);
    refreshGame(game.id);
    reloadCurrentGameState();
    setStatus(dep.ok ? summary : dep.message, !dep.ok);
}

void Backend::exportR2ModmanCode() {
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!p)
        return;
    QString err;
    const QByteArray payload = PackSync::encodeR2ModmanPayload(*p, &err);
    if (payload.isEmpty()) {
        setStatus(err, true);
        return;
    }

    setBusy(true);
    setStatus(tr("Uploading profile code to Thunderstore..."));
    QNetworkRequest req(QUrl("https://thunderstore.io/api/experimental/legacyprofile/create/"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.post(req, payload);
    connect(reply, &QNetworkReply::finished, this, [this, reply, locker]() {
        reply->deleteLater();
        setBusy(false);
        if (reply->error() != QNetworkReply::NoError) {
            setStatus(tr("Profile code upload failed: %1").arg(reply->errorString()), true);
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString key = obj.value("key").toString();
        if (key.isEmpty()) {
            setStatus(tr("Thunderstore did not return a profile code."), true);
            return;
        }
        m_lastExportCode = key;
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(key);
        emit syncChanged();
        setStatus(tr("Exported r2modman/Gale code %1 (copied to clipboard).").arg(key));
    });
}

void Backend::startR2Import(const QString &gameId,
                            const QString &targetProfileName,
                            const R2ProfileImport &imported,
                            const QString &extractedDir) {
    const GameEntry *found = gameById(gameId);
    if (!found) {
        if (!extractedDir.isEmpty())
            QDir(extractedDir).removeRecursively();
        setStatus(tr("That game is no longer in the list."), true);
        return;
    }
    const GameEntry game = *found;
    QString profName = targetProfileName.trimmed().isEmpty()
                           ? (imported.profileName.isEmpty() ? QStringLiteral("Imported") : imported.profileName)
                           : targetProfileName.trimmed();
    if (profName.compare("Vanilla", Qt::CaseInsensitive) == 0)
        profName = QStringLiteral("Imported");

    m_deployer.createProfile(game.id, profName);
    m_deployer.setActiveProfile(game.id, profName);
    refreshGame(game.id);
    reloadCurrentGameState();

    if (!m_r2Import.extractedDir.isEmpty())
        QDir(m_r2Import.extractedDir).removeRecursively();
    m_r2Import = {game.id, profName, {}, imported.modStrings, imported.enabledByMod, extractedDir, 0, 0};

    if (imported.modStrings.isEmpty()) {
        finishR2Import();
        return;
    }

    setBusy(true);
    setStatus(tr("Importing %1 mods into '%2'...").arg(imported.modStrings.size()).arg(profName));
    if (!game.thunderstoreSlug.isEmpty()) {
        m_r2Import.catalogSlug = game.thunderstoreSlug;
        m_store.fetchThunderstoreCatalog(game.thunderstoreSlug, false);
    } else {
        queueR2ImportPackages({});
    }
}

void Backend::queueR2ImportPackages(const QList<StorePackage> &catalog) {
    const GameEntry *found = gameById(m_r2Import.gameId);
    if (!found) {
        if (!m_r2Import.extractedDir.isEmpty())
            QDir(m_r2Import.extractedDir).removeRecursively();
        m_r2Import = {};
        setBusy(!m_setup.gameId.isEmpty() || m_downloading || !m_downloadQueue.isEmpty());
        setStatus(tr("That game is no longer in the list."), true);
        return;
    }
    const GameEntry game = *found;

    QHash<QString, StorePackage> byFullName;
    for (const StorePackage &p : catalog)
        byFullName.insert(p.fullName.toLower(), p);

    for (const QString &modStr : m_r2Import.modStrings) {
        const int lastDash = modStr.lastIndexOf('-');
        const QString fullName = lastDash > 0 ? modStr.left(lastDash) : modStr;
        const QString version = lastDash > 0 ? modStr.mid(lastDash + 1) : QStringLiteral("1.0.0");
        const int firstDash = fullName.indexOf('-');
        const QString owner = firstDash > 0 ? fullName.left(firstDash) : QString();
        const QString name = firstDash > 0 ? fullName.mid(firstDash + 1) : fullName;

        StorePackage pkg;
        if (byFullName.contains(fullName.toLower())) {
            const StorePackage listed = byFullName.value(fullName.toLower());
            pkg = StoreClient::installable(listed);
            // If installable() kept the real Thunderstore URL and the pack asks for a specific version, pin it.
            const QString tsPrefix = QStringLiteral("https://thunderstore.io/package/download/");
            if (pkg.downloadUrl == listed.downloadUrl && pkg.downloadUrl.startsWith(tsPrefix)
                && !owner.isEmpty() && !name.isEmpty() && !version.isEmpty() && version != pkg.latestVersion) {
                pkg.latestVersion = version;
                pkg.downloadUrl = QStringLiteral("%1%2/%3/%4/").arg(tsPrefix, owner, name, version);
            }
        } else if (!owner.isEmpty() && !name.isEmpty()) {
            pkg.fullName = fullName;
            pkg.owner = owner;
            pkg.name = name;
            pkg.latestVersion = version;
            pkg.source = QStringLiteral("thunderstore");
            pkg.downloadUrl = QStringLiteral("https://thunderstore.io/package/download/%1/%2/%3/").arg(owner, name, version);
            pkg = StoreClient::installable(pkg);
        } else {
            ++m_r2Import.failedCount;
            continue;
        }

        const bool enabled = m_r2Import.enabledByMod.value(fullName, true);
        m_downloadQueue.append({game, m_r2Import.profile, pkg, false, true, enabled});
    }
    processDownloadQueue();
}

void Backend::finishR2Import() {
    const R2ImportRun run = m_r2Import;
    m_r2Import = {};
    const auto cleanupDir = [&]() {
        if (!run.extractedDir.isEmpty())
            QDir(run.extractedDir).removeRecursively();
    };

    const GameEntry *found = gameById(run.gameId);
    if (!found) {
        cleanupDir();
        setBusy(!m_setup.gameId.isEmpty() || m_downloading || !m_downloadQueue.isEmpty());
        setStatus(tr("That game is no longer in the list."), true);
        return;
    }
    const GameEntry game = *found;

    if (!run.extractedDir.isEmpty()) {
        if (QDir(run.extractedDir + "/BepInEx/config").exists())
            PackSync::restoreConfigsFromDir(run.extractedDir + "/BepInEx/config", game.installPath, QStringLiteral("BepInEx/config"));
        if (QDir(run.extractedDir + "/config").exists())
            PackSync::restoreConfigsFromDir(run.extractedDir + "/config", game.installPath, QStringLiteral("BepInEx/config"));
        cleanupDir();
    }

    const DeployResult dep = m_deployer.deployProfile(game, run.profile, m_autoPatchProton);
    refreshGame(game.id);
    reloadCurrentGameState();
    emit storeChanged();
    setBusy(!m_setup.gameId.isEmpty() || m_downloading || !m_downloadQueue.isEmpty());

    if (!dep.ok) {
        setStatus(dep.message, true);
    } else if (run.failedCount > 0) {
        setStatus(tr("Imported '%1' (%2 mods installed, %3 failed).")
                      .arg(run.profile)
                      .arg(run.installedCount)
                      .arg(run.failedCount),
                  run.installedCount == 0);
    } else if (run.installedCount > 0) {
        setStatus(tr("Imported '%1' (%2 mods installed).").arg(run.profile).arg(run.installedCount));
    } else {
        setStatus(tr("Imported '%1'.").arg(run.profile));
    }
}

void Backend::importR2ModmanCode(const QString &codeOrPayload, const QString &targetProfileName) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const QString targetGameId = g->id;
    const QString trimmed = codeOrPayload.trimmed();
    if (trimmed.isEmpty())
        return;

    auto handlePayload = [this, targetGameId, targetProfileName](const QByteArray &raw) {
        const QString extractDir = m_deployer.dataRoot() + "/cache/r2-import-" + QUuid::createUuid().toString(QUuid::Id128);
        R2ProfileImport imported;
        QString err;
        if (!PackSync::decodeR2ModmanPayload(raw, extractDir, &imported, &err)) {
            QDir(extractDir).removeRecursively();
            setStatus(err, true);
            return;
        }
        startR2Import(targetGameId, targetProfileName, imported, extractDir);
    };

    if (trimmed.startsWith("#r2modman")) {
        handlePayload(trimmed.toUtf8());
        return;
    }

    setBusy(true);
    setStatus(tr("Fetching profile code %1...").arg(trimmed));
    QNetworkRequest req(QUrl(QStringLiteral("https://thunderstore.io/api/experimental/legacyprofile/get/%1/").arg(trimmed)));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, handlePayload, locker]() {
        reply->deleteLater();
        setBusy(false);
        if (reply->error() != QNetworkReply::NoError) {
            setStatus(tr("Profile code lookup failed: %1").arg(reply->errorString()), true);
            return;
        }
        handlePayload(reply->readAll());
    });
}

void Backend::toggleLanShare() {
    if (m_packSync.isLanSharing()) {
        m_packSync.stopLanShare();
        setStatus(tr("Stopped LAN pack share."));
        return;
    }

    exportUniversalPack();
    if (m_lastBundlePath.isEmpty())
        return;

    QString url, err;
    if (!m_packSync.startLanShare(m_lastBundlePath, &url, &err)) {
        setStatus(err, true);
        return;
    }
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(url);
    setStatus(tr("Sharing pack on LAN: %1 (copied)").arg(url));
}
