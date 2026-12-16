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
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_setup.catalogSlug.clear();
                    installSetupPackages(StoreClient::detectCoreLoaderPackages(packages));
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
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(reason);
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
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(message);
            });

    connect(&m_store, &StoreClient::downloadFinished, this, [this](const QString &destPath, const QVariantMap &ctx) {
        const QString kind = ctx.value("kind").toString();
        if (kind == "store_pkg") {
            m_downloading = false;
            if (const int packIndex = ctx.value("packIndex", -1).toInt(); packIndex >= 0) {
                packDownloadDone(packIndex, destPath);
                processDownloadQueue();
                return;
            }
            const GameEntry *g = gameById(ctx.value("gameId").toString());
            const bool isSetup = ctx.value("isSetup").toBool();
            if (!g) {
                if (isSetup)
                    failSetup(tr("That game is no longer in the list."));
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
            bool ok = m_deployer.installFromPath(targetGame, prof, destPath, hint, nullptr, &err);
            QFile::remove(destPath);
            if (ok) {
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
            setBusy(false);
            importPackFile(ctx.value("gameId").toString(), destPath, ctx.value("profile").toString());
            QFile::remove(destPath);
        }
    });

    connect(&m_store, &StoreClient::downloadError, this, [this](const QString &, const QString &message, const QVariantMap &ctx) {
        const QString text = tr("Download failed: %1").arg(message);
        if (ctx.value("kind").toString() == "store_pkg")
            m_downloading = false;
        if (const int packIndex = ctx.value("packIndex", -1).toInt(); packIndex >= 0) {
            packDownloadDone(packIndex, {});
            processDownloadQueue();
            return;
        }
        if (ctx.value("isSetup").toBool())
            failSetup(text);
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
    // It holds the Nexus key, so nobody else on this computer gets to read it.
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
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

QString Backend::moddedProfile() const {
    const ProfileEntry *active = m_currentState.findProfile(m_currentState.activeProfile);
    if (!active || !active->isVanilla)
        return {};
    const auto hasMods = [](const ProfileEntry &p) {
        return !p.isVanilla && std::any_of(p.mods.cbegin(), p.mods.cend(), [](const ModEntry &m) { return m.enabled; });
    };
    const ProfileEntry *last = m_currentState.findProfile(m_currentState.lastModdedProfile);
    if (last && hasMods(*last))
        return last->name;
    const auto any = std::find_if(m_currentState.profiles.cbegin(), m_currentState.profiles.cend(), hasMods);
    return any == m_currentState.profiles.cend() ? QString() : any->name;
}

bool Backend::needsDeploy() const {
    return m_currentState.needsDeploy();
}

bool Backend::profileHasLoader(const ProfileEntry &profile, const QString &loaderType) {
    // A stray mod can bring the other Unity loader along, which doesn't make this game's work.
    return std::any_of(profile.mods.cbegin(), profile.mods.cend(), [&](const ModEntry &m) {
        return m.enabled && StoreClient::loaderFamily(m.id).compare(loaderType, Qt::CaseInsensitive) == 0;
    });
}

bool Backend::modSetupReady() const {
    const GameEntry *g = selectedGame();
    if (!g || !g->modsAvailable || g->modsBlocked)
        return true;

    const bool vanilla = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0;
    const bool protonOk = vanilla || !m_protonReport.prefixExists || m_protonReport.effectiveOverrides.isEmpty()
                          || m_protonReport.prefixPatched || m_protonReport.steamLaunchWired;
    auto hasLoaderInProfile = [&]() {
        return std::any_of(m_currentState.profiles.cbegin(), m_currentState.profiles.cend(), [&](const ProfileEntry &p) {
            return (vanilla || p.name == m_currentState.activeProfile) && profileHasLoader(p, g->loaderType);
        });
    };

    if (g->loaderType == "BepInEx" || g->loaderType == "MelonLoader" || g->loaderType == "Lovely") {
        // While mods are paused, any pack that has the loader counts.
        const bool installed = hasLoaderInProfile()
                               || (g->loaderType == "BepInEx" && QFileInfo(g->installPath + "/winhttp.dll").isFile()
                                   && QDir(g->installPath + "/BepInEx/core").exists())
                               || (g->loaderType == "MelonLoader" && QFileInfo(g->installPath + "/version.dll").isFile()
                                   && QDir(g->installPath + "/MelonLoader").exists());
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
    if (g->loaderType == "BepInEx")
        return tr("Installs the BepInEx version this game needs and configures Proton so mods load automatically.");
    if (g->loaderType == "MelonLoader")
        return tr("Installs MelonLoader and configures Proton so mods load automatically.");
    if (g->loaderType == "UnrealPak" || g->loaderType == "UE4SS")
        return tr("Creates the folder Unreal loads .pak mods from, so downloaded mods work when you drop them here.");
    if (g->loaderType == "REDengine")
        return tr("Creates the game's mods folder, so downloaded mods work when you drop them here.");
    return tr("This game has no standard mod loader. Modbox links the mods you drop here straight into the game folder.");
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
    auto friendlyKind = [](const QString &k) {
        if (k == "unreal_pak") return QStringLiteral("Unreal .pak");
        if (k == "bepinex") return QStringLiteral("BepInEx");
        if (k == "melonloader") return QStringLiteral("MelonLoader");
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
        out.append(map);
    }
    return out;
}

QVariantMap Backend::protonReport() const {
    return m_protonReport.toVariantMap();
}

QVariantList Backend::storePackages() const {
    QSet<QString> installedIds;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods)
            installedIds.insert(m.id.toLower());
    }

    const QList<StorePackage> filtered = StoreClient::filterAndSort(m_rawCatalog, m_storeQuery, m_storeSort);
    QVariantList out;
    const int limit = std::min<int>(filtered.size(), 80);
    for (int i = 0; i < limit; ++i) {
        StorePackage pkg = filtered[i];
        pkg.installed = installedIds.contains(pkg.fullName.toLower());
        out.append(pkg.toVariantMap());
    }
    return out;
}

// Short names to pick from: "BepInEx.cfg", or "SomeMod/settings.ini" inside the config folder.
QStringList Backend::configFileLabels() const {
    QStringList labels;
    for (const QString &path : m_configFiles) {
        const qsizetype config = path.lastIndexOf("/config/", -1, Qt::CaseInsensitive);
        labels << (config >= 0 ? path.mid(config + 8) : QFileInfo(path).fileName());
    }
    return labels;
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
}

void Backend::setStoreSort(const QString &sort) {
    if (m_storeSort == sort)
        return;
    m_storeSort = sort;
    emit storeChanged();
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
        g->loaderType = GameDiscovery::loaderTypeFor(g->loaderType, g->thunderstoreSlug);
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
            if (m.id.startsWith(Deployer::packSettingsPrefix())) {
                --g->totalModCount;
                continue;
            }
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
    g.loaderType = loaderType; // Left empty, enrichMetadata works it out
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
    if (!loaderType.trimmed().isEmpty() && loaderType.trimmed() != g->loaderType)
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
    QString err;
    if (!m_deployer.deleteProfile(g->id, name, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Deleted profile %1").arg(name));
}

void Backend::toggleMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return;
    for (const ModEntry &m : p->mods) {
        if (m.id == modId) {
            QString err;
            const bool nextEnabled = !m.enabled;
            if (!m_deployer.setModEnabled(g->id, p->name, modId, nextEnabled, &err)) {
                setStatus(err, true);
                return;
            }
            const QString name = m.name; // m belongs to the state reloaded below
            const DeployResult res = m_deployer.deployProfile(*g, p->name, m_autoPatchProton);
            reloadCurrentGameState();
            if (!res.ok)
                setStatus(res.message, true);
            else
                setStatus(nextEnabled ? tr("Turned on %1").arg(name) : tr("Turned off %1").arg(name));
            return;
        }
    }
}

void Backend::moveMod(const QString &modId, int delta) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString err;
    if (!m_deployer.moveModPriority(g->id, m_currentState.activeProfile, modId, delta, &err)) {
        setStatus(err, true);
        return;
    }
    const DeployResult res = m_deployer.deployProfile(*g, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok)
        setStatus(res.message, true);
}

void Backend::removeMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString err;
    if (!m_deployer.removeMod(g->id, m_currentState.activeProfile, modId, &err)) {
        setStatus(err, true);
        return;
    }
    const DeployResult res = m_deployer.deployProfile(*g, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    emit storeChanged();
    if (!res.ok)
        setStatus(res.message, true);
    else
        setStatus(tr("Removed mod"));
}

void Backend::installLocalMod(const QString &localPathOrUrl) {
    const GameEntry *g = selectedGame();
    if (!g || refusedForAntiCheat(*g))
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
        QProcess::startDetached("/bin/sh", {"-c", game.customLaunchCommand}, game.installPath);
        setStatus(tr("Launching %1...").arg(game.title));
    } else if (!game.appId.isEmpty() && game.source == "Steam") {
        QProcess::startDetached("steam", {"-applaunch", game.appId});
        setStatus(tr("Launching %1 via Steam...").arg(game.title));
    } else {
        setStatus(tr("Mods applied for %1 — start the game from your launcher.").arg(game.title));
    }
}

void Backend::launchWithMods() {
    const GameEntry *g = selectedGame();
    const QString profile = moddedProfile();
    if (!g)
        return;
    if (!profile.isEmpty()) {
        m_deployer.setActiveProfile(g->id, profile);
        reloadCurrentGameState();
    }
    launchCurrentGame();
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
        m_store.fetchNexusTrending(g->nexusDomain, m_nexusApiKey);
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
    if (!g || urls.isEmpty() || refusedForAntiCheat(*g))
        return;
    for (const QUrl &u : urls) {
        const QString path = u.isLocalFile() ? u.toLocalFile() : u.toString();
        if (path.endsWith(".modbox.zip", Qt::CaseInsensitive) || path.endsWith(".modbox.json", Qt::CaseInsensitive)
            || path.endsWith(".r2z", Qt::CaseInsensitive)) {
            importUniversalPack(path);
            return;
        }
    }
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

// Never put mods into an online game, also when it is linked to a mod page by hand.
bool Backend::refusedForAntiCheat(const GameEntry &game) {
    if (game.modsBlocked)
        setStatus(tr("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your "
                     "account banned.").arg(game.title), true);
    return game.modsBlocked;
}

void Backend::runOneClickSetup() {
    const GameEntry *g = selectedGame();
    if (!g || m_busy || !m_setup.gameId.isEmpty())
        return;
    if (refusedForAntiCheat(*g))
        return;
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
    if ((g->loaderType == "BepInEx" || g->loaderType == "MelonLoader") && unity.nativeLinux) {
        failSetup(tr("%1 is running its Linux version, which these mods can't load into. In Steam, open "
                     "Properties > Compatibility, force Proton, let it update, then run setup again.").arg(g->title));
        return;
    }
    if ((g->loaderType == "UnrealPak" || g->loaderType == "UE4SS")
        && Deployer::findUnrealPaksDir(g->installPath).isEmpty()) {
        failSetup(tr("Couldn't find the Paks folder in %1, so there is nowhere to put mods.").arg(g->installPath));
        return;
    }

    if (!g->thunderstoreSlug.isEmpty()) {
        setStatus(tr("Checking required mod loaders for %1...").arg(g->title));
        m_setup.catalogSlug = g->thunderstoreSlug;
        m_store.fetchThunderstoreCatalog(g->thunderstoreSlug, false);
    } else {
        installSetupPackages({});
    }
}

// The catalog itself shows which of Unity's loaders a community uses, also when Modbox's list
// doesn't know that community yet. Where mod files go depends on it.
void Backend::adoptLoaderType(const QList<StorePackage> &packages) {
    const GameEntry *g = gameById(m_setup.gameId);
    if (g->loaderType != "BepInEx" && g->loaderType != "MelonLoader" && g->loaderType != "Generic")
        return;
    for (const StorePackage &pkg : packages) {
        const QString family = StoreClient::loaderFamily(pkg.fullName);
        const QString type = family == "melonloader" ? QStringLiteral("MelonLoader")
                             : family == "bepinex"   ? QStringLiteral("BepInEx")
                                                     : QString();
        if (type.isEmpty() || type == g->loaderType)
            continue;
        GameModState state = m_deployer.loadState(g->id);
        state.loaderTypeOverride = type;
        if (m_deployer.saveState(state))
            refreshGame(state.gameId);
        return;
    }
}

void Backend::installSetupPackages(QList<StorePackage> packages) {
    const GameEntry *g = gameById(m_setup.gameId);
    if (!g) {
        failSetup(tr("That game is no longer in the list."));
        return;
    }
    adoptLoaderType(packages);
    g = gameById(m_setup.gameId);
    const UnityBuild unity = GameDiscovery::inspectUnity(g->installPath);
    const bool melon = g->loaderType == "MelonLoader";
    if (packages.isEmpty() && (melon || g->loaderType == "BepInEx")) {
        packages = {melon ? StoreClient::melonLoaderFor(unity) : StoreClient::bepInExFor(unity)};
        if (packages.first().fullName.isEmpty()) {
            failSetup(tr("Modbox has no mod loader that fits this version of %1.").arg(g->title));
            return;
        }
    }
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
        const StorePackage pkg = StoreClient::installable(listed, unity);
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
    else if (!loaders.isEmpty() && GameDiscovery::inspectUnity(game.installPath).il2cpp)
        setStatus(tr("%1 is set up with %2. Add mods, then click Play with Mods. The first start takes a few minutes "
                     "while %2 prepares the game.").arg(game.title, loaders));
    else if (!loaders.isEmpty())
        setStatus(tr("%1 is set up with %2. Add mods, then click Play with Mods.").arg(game.title, loaders));
    else if (unreal || game.loaderType == "REDengine" || game.loaderType == "Recomp")
        setStatus(tr("%1 is ready for mods! Drop any downloaded mod file onto Modbox.").arg(game.title));
    else
        setStatus(tr("%1 has no mod loader to install. Drop a mod onto Modbox and it goes into the game folder.").arg(game.title));
}

void Backend::installStorePackage(const QString &fullName) {
    const GameEntry *g = selectedGame();
    if (!g || refusedForAntiCheat(*g))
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

    int queued = 0;
    for (const StorePackage &pkg : chain) {
        if (pkg.fullName.compare(fullName, Qt::CaseInsensitive) != 0
            && alreadyInstalled.contains(pkg.fullName.toLower())) {
            continue;
        }
        m_downloadQueue.append({game, m_currentState.activeProfile,
                                StoreClient::installable(pkg, GameDiscovery::inspectUnity(game.installPath))});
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
        else
            setBusy(!m_setup.gameId.isEmpty());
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
        {"packIndex", job.packIndex},
    };
    if (job.packIndex >= 0)
        setStatus(tr("Downloading %1 (%2 of %3)...").arg(job.pkg.name).arg(job.packIndex + 1).arg(m_pack->install.downloads.size()));
    else
        setStatus(tr("Downloading %1 %2...").arg(job.pkg.name, job.pkg.latestVersion));
    m_store.downloadToFile(job.pkg.downloadUrl, dest, ctx);
}

void Backend::patchProtonPrefix() {
    const GameEntry *g = selectedGame();
    if (!g || !m_protonReport.prefixExists) {
        setStatus(tr("Proton prefix user.reg not found — launch the game once first."), true);
        return;
    }
    QString err;
    if (!ProtonBridge::patchUserReg(m_protonReport.userRegPath, g->id, m_protonReport.effectiveOverrides, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Wired Proton prefix DLL overrides automatically."));
}

void Backend::unpatchProtonPrefix() {
    const GameEntry *g = selectedGame();
    if (!g || !m_protonReport.prefixExists)
        return;
    QString err;
    if (!ProtonBridge::unpatchUserReg(m_protonReport.userRegPath, g->id, &err)) {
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
    const QString normalized = ProtonBridge::normalizeOverride(dllOverride);
    if (normalized.isEmpty()) {
        setStatus(tr("\"%1\" isn't a DLL override. Write it like dinput8=n,b.").arg(dllOverride.trimmed()), true);
        return;
    }
    GameModState st = m_deployer.loadState(g->id);
    if (ProfileEntry *p = st.findProfile(st.activeProfile)) {
        if (!p->dllOverrides.contains(normalized))
            p->dllOverrides << normalized;
        m_deployer.saveState(st);
        reloadCurrentGameState();
        setStatus(tr("Added DLL override %1").arg(normalized));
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

QString Backend::savePackFile() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return {};
    if (p->mods.isEmpty()) {
        setStatus(tr("This pack has no mods to share yet."), true);
        return {};
    }
    const QString dest = m_deployer.dataRoot() + "/packs/" + Deployer::sanitizeModId(g->id + "-" + p->name) + ".modbox.zip";
    QString err;
    if (!PackSync::exportUniversalBundleZip(*g, *p, m_deployer, dest, &err)) {
        setStatus(err, true);
        return {};
    }
    m_lastBundlePath = dest;
    emit syncChanged();
    return dest;
}

void Backend::exportUniversalPack() {
    if (const QString path = savePackFile(); !path.isEmpty())
        setStatus(tr("Exported universal pack to %1").arg(path));
}

void Backend::importUniversalPack(const QString &bundlePathOrUrl, const QString &targetProfileName) {
    const GameEntry *g = selectedGame();
    QString input = bundlePathOrUrl.trimmed();
    if (!g || input.isEmpty())
        return;
    if (input.startsWith("#r2modman") || !QUuid::fromString(input).isNull()) {
        importR2ModmanCode(input, targetProfileName);
        return;
    }
    if (input.startsWith("file://"))
        input = QUrl(input).toLocalFile();
    if (input.startsWith("~/"))
        input.replace(0, 1, QDir::homePath());

    if (input.startsWith("http://") || input.startsWith("https://")) {
        setBusy(true);
        setStatus(tr("Pulling universal pack from LAN/URL..."));
        const QString dest = m_deployer.dataRoot() + "/downloads/pulled-pack";
        m_store.downloadToFile(input, dest, {{"kind", "bundle_pull"}, {"profile", targetProfileName}, {"gameId", g->id}});
        return;
    }
    importPackFile(g->id, input, targetProfileName);
}

void Backend::importPackFile(const QString &gameId, const QString &path, const QString &profileName) {
    const GameEntry *g = gameById(gameId);
    if (!g) {
        setStatus(tr("That game is no longer in the list."), true);
        return;
    }
    if (m_pack) {
        setStatus(tr("Another pack is still being imported. Try again when it is done."), true);
        return;
    }
    auto run = std::make_unique<PackRun>();
    run->game = *g;
    QString err;
    if (!PackSync::readPack(*g, path, m_deployer.dataRoot(), &run->pack, &err, m_thunderstoreUrl)) {
        setStatus(err, true);
        return;
    }
    if (const QString reason = PackSync::refusal(*g, run->pack, m_deployer.dataRoot(), m_communities); !reason.isEmpty()) {
        setStatus(reason, true);
        return;
    }
    run->previousProfile = m_deployer.loadState(gameId).activeProfile;
    if (!PackSync::installPack(*g, profileName, run->pack, m_deployer, &run->install, &err)) {
        setStatus(err, true);
        return;
    }
    m_pack = std::move(run);
    m_pack->waiting = int(m_pack->install.downloads.size());
    for (int i = 0; i < m_pack->waiting; ++i)
        m_downloadQueue.append({m_pack->game, m_pack->install.profileName, m_pack->install.downloads[i].pkg, false, i});
    reloadCurrentGameState();
    if (m_pack->waiting == 0) {
        finishPackImport();
        return;
    }
    setBusy(true);
    processDownloadQueue();
}

// Without an archive the download failed.
void Backend::packDownloadDone(int index, const QString &archivePath) {
    if (!m_pack)
        return;
    const PackMod &mod = m_pack->install.downloads[index];
    const bool ok = !archivePath.isEmpty()
                    && PackSync::installDownloaded(m_pack->game, m_pack->install.profileName, mod, archivePath, m_deployer);
    if (!archivePath.isEmpty())
        QFile::remove(archivePath);
    if (!ok && !m_pack->retried.contains(index)) {
        // With dozens of downloads in a row, one hiccup is normal: each gets a second try.
        m_pack->retried.insert(index);
        m_downloadQueue.prepend({m_pack->game, m_pack->install.profileName, mod.pkg, false, index});
        return;
    }
    if (ok)
        ++m_pack->install.installed;
    else
        m_pack->install.failed << mod.pkg.name;
    if (--m_pack->waiting == 0)
        finishPackImport();
    else if (ok && selectedGameId() == m_pack->game.id)
        reloadCurrentGameState();
}

void Backend::finishPackImport() {
    const std::unique_ptr<PackRun> run = std::move(m_pack);
    const GameEntry game = gameById(run->game.id) ? *gameById(run->game.id) : run->game;
    const PackInstall &done = run->install;
    const auto list = [](const QStringList &names) {
        return names.size() <= 6 ? names.join(", ") : tr("%1 and %2 more").arg(names.mid(0, 6).join(", ")).arg(names.size() - 6);
    };

    if (done.installed == 0 && !run->pack.mods.isEmpty()) {
        // Nothing arrived, so don't leave an empty pack behind for every attempt.
        m_deployer.deleteProfile(game.id, done.profileName);
        m_deployer.setActiveProfile(game.id, run->previousProfile);
        refreshGame(game.id);
        reloadCurrentGameState();
        setBusy(m_downloading || !m_downloadQueue.isEmpty());
        setStatus(tr("None of the mods in this pack could be installed: %1. Check your internet connection and try again.")
                      .arg(list(done.failed)), true);
        return;
    }

    const int settings = PackSync::finishPack(game, done.profileName, run->pack, m_deployer);
    // The user may have picked another pack while this one was downloading; then it waits its turn.
    const bool active = m_deployer.loadState(game.id).activeProfile == done.profileName;
    DeployResult res;
    if (active)
        res = m_deployer.deployProfile(game, done.profileName, m_autoPatchProton);
    refreshGame(game.id);
    reloadCurrentGameState();
    emit storeChanged();
    setBusy(m_downloading || !m_downloadQueue.isEmpty());

    QStringList report{tr("Imported %1 for %2: %3 of %4 mods installed.")
                           .arg(done.profileName, game.title)
                           .arg(done.installed)
                           .arg(run->pack.mods.size() + run->pack.unavailable.size())};
    if (settings > 0)
        report << tr("Settings files: %1.").arg(settings);
    if (!done.failed.isEmpty())
        report << tr("Couldn't be installed: %1.").arg(list(done.failed));
    if (!run->pack.unavailable.isEmpty())
        report << tr("Not on Thunderstore, so ask your friend for: %1.").arg(list(run->pack.unavailable));
    if (run->pack.skippedFiles > 0)
        report << tr("Files left out because they aren't settings: %1.").arg(run->pack.skippedFiles);
    bool problem = !done.failed.isEmpty() || !run->pack.unavailable.isEmpty();
    if (active && !res.ok) {
        report << res.message;
        problem = true;
    } else if (active) {
        const GameModState state = m_deployer.loadState(game.id);
        const ProfileEntry *profile = state.findProfile(done.profileName);
        const ProtonReport proton = ProtonBridge::inspect(game, profile ? *profile : ProfileEntry{}, m_deployer.dataRoot());
        if (!proton.effectiveOverrides.isEmpty() && !proton.prefixPatched && !proton.steamLaunchWired) {
            report << tr("Modbox can't find this game's Proton prefix yet, so start the game once and then click Play with Mods.");
            problem = true;
        }
    }
    setStatus(report.join(' '), problem);
}

void Backend::exportR2ModmanCode() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return;
    QString err;
    QStringList leftOut;
    const QByteArray payload = PackSync::encodeR2ModmanPayload(*g, *p, &leftOut, &err);
    if (payload.isEmpty()) {
        setStatus(err, true);
        return;
    }

    setBusy(true);
    setStatus(tr("Uploading profile code to Thunderstore..."));
    QNetworkRequest req(QUrl(m_thunderstoreUrl + "/api/experimental/legacyprofile/create/"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(60000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.post(req, payload);
    connect(reply, &QNetworkReply::finished, this, [this, reply, locker, leftOut]() {
        reply->deleteLater();
        setBusy(m_downloading);
        if (reply->error() != QNetworkReply::NoError) {
            setStatus(tr("Profile code upload failed: %1").arg(reply->errorString()), true);
            return;
        }
        const QString key = QJsonDocument::fromJson(reply->readAll()).object().value("key").toString();
        if (key.isEmpty()) {
            setStatus(tr("Thunderstore did not return a profile code."), true);
            return;
        }
        m_lastExportCode = key;
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(key);
        emit syncChanged();
        QString text = tr("Exported r2modman/Gale code %1 (copied to clipboard).").arg(key);
        if (!leftOut.isEmpty())
            text += " " + tr("Not in it, because they aren't from Thunderstore: %1.").arg(leftOut.join(", "));
        setStatus(text, !leftOut.isEmpty());
    });
}

void Backend::importR2ModmanCode(const QString &codeOrPayload, const QString &targetProfileName) {
    const GameEntry *g = selectedGame();
    const QString input = codeOrPayload.trimmed();
    if (!g || input.isEmpty())
        return;

    const auto importText = [this, targetProfileName, gameId = g->id](const QByteArray &text) {
        const QString path = m_deployer.dataRoot() + "/downloads/profile-code";
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush())
            importPackFile(gameId, path, targetProfileName);
        else
            setStatus(tr("Can't open %1.").arg(path), true);
        file.remove();
    };
    if (input.startsWith("#r2modman")) {
        importText(input.toUtf8());
        return;
    }
    const QUuid code = QUuid::fromString(input);
    if (code.isNull()) {
        if (input.contains('/'))
            importUniversalPack(input, targetProfileName);
        else
            setStatus(tr("That isn't a profile code. Codes look like 0187a2b4-5c6d-7e8f-9a0b-1c2d3e4f5a6b."), true);
        return;
    }

    setBusy(true);
    setStatus(tr("Fetching profile code %1...").arg(code.toString(QUuid::WithoutBraces)));
    QNetworkRequest req(QUrl(m_thunderstoreUrl + "/api/experimental/legacyprofile/get/" + code.toString(QUuid::WithoutBraces) + "/"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(30000);

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received) {
        if (received > 64 * 1024 * 1024)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, importText, locker]() {
        reply->deleteLater();
        setBusy(m_downloading);
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404) {
            setStatus(tr("Thunderstore doesn't know that code. It may be mistyped, or too old."), true);
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            setStatus(tr("Profile code lookup failed: %1").arg(reply->errorString()), true);
            return;
        }
        importText(reply->readAll());
    });
}

QString Backend::lanFirewallCommand() const {
    QFile ufw("/etc/ufw/ufw.conf");
    if (!m_packSync.isLanSharing() || !ufw.open(QIODevice::ReadOnly) || !ufw.readAll().contains("\nENABLED=yes"))
        return {};
    return QStringLiteral("sudo ufw allow %1/tcp").arg(m_packSync.lanSharePort());
}

void Backend::toggleLanShare() {
    if (m_packSync.isLanSharing()) {
        m_packSync.stopLanShare();
        setStatus(tr("Stopped LAN pack share."));
        return;
    }

    const QString path = savePackFile();
    if (path.isEmpty())
        return;
    QString url, err;
    if (!m_packSync.startLanShare(path, &url, &err)) {
        setStatus(err, true);
        return;
    }
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(url);
    setStatus(tr("Sharing pack on LAN: %1 (copied)").arg(url));
}
