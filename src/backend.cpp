#include "backend.h"

#include "pathsafety.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QEventLoop>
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
#include <QHostAddress>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>
#include <memory>
#include <utility>

#include "configeditor.h"
#include "loadorder.h"
#include "logreader.h"
#include "pluginfile.h"
#include "protonbridge.h"
#include "stardew.h"

// What people paste and drop: file:// links, ~/ and quotes around a path.
static QString localPath(const QString &typed) {
    QString path = typed.trimmed();
    if (path.size() > 1 && (path.startsWith('"') || path.startsWith('\'')) && path.endsWith(path[0]))
        path = path.mid(1, path.size() - 2);
    if (path.startsWith("file://"))
        path = QUrl(path).toLocalFile();
    if (path == "~" || path.startsWith("~/"))
        path.replace(0, 1, QDir::homePath());
    return path;
}

static bool isPackFile(const QString &path) {
    const QString file = path.contains("://") ? QUrl(path).path() : path;
    return file.endsWith(".modbox.zip", Qt::CaseInsensitive) || file.endsWith(".modbox.json", Qt::CaseInsensitive)
           || file.endsWith(".r2z", Qt::CaseInsensitive);
}

// Download links often end in "download" or a number, and Modbox tells archives by their name.
static QString withArchiveSuffix(const QString &path) {
    static const QSet<QString> known = {"zip", "7z", "rar"};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return path;
    const QByteArray head = file.read(8);
    file.close();
    const QString suffix = head.startsWith("PK\3\4") ? "zip" : head.startsWith("7z\xbc\xaf") ? "7z" : head.startsWith("Rar!") ? "rar" : "";
    if (suffix.isEmpty() || known.contains(QFileInfo(path).suffix().toLower()))
        return path;
    const QString renamed = path + "." + suffix;
    QFile::remove(renamed);
    return QFile::rename(path, renamed) ? renamed : path;
}

Backend::Backend(const DiscoveryPaths &paths, const QString &dataRoot, bool autoDiscover, QObject *parent)
    : QObject(parent),
      m_paths(paths),
      m_deployer(dataRoot),
      m_saves(m_deployer.dataRoot() + "/saves"),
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
            whenFree([this](const QString &source, const QString &community, const QList<StorePackage> &packages) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = false;
                    m_storeUnavailableReason.clear();
                    m_rawCatalog = packages;
                    m_storeStatus = tr("%1 mods available on %2").arg(packages.size()).arg(source);
                    emit storeChanged();
                }
                if (const GameEntry *g = selectedGame(); g && source == "thunderstore" && community.compare(g->thunderstoreSlug, Qt::CaseInsensitive) == 0) {
                    setUpdateCatalog(community, packages);
                    emit profileStateChanged();
                    if (m_checkingUpdates)
                        finishOneUpdateCheck();
                }
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0) {
                    m_setup.catalogSlug.clear();
                    installSetupPackages(StoreClient::detectCoreLoaderPackages(packages));
                }
            }));

    connect(&m_store, &StoreClient::catalogUnavailable, this,
            whenFree([this](const QString &source, const QString &community, const QString &reason) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = true;
                    m_storeUnavailableReason = reason;
                    m_rawCatalog.clear();
                    m_storeStatus.clear();
                    emit storeChanged();
                }
                if (source == "thunderstore" && m_checkingUpdates)
                    finishOneUpdateCheck(reason);
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(reason);
            }));

    connect(&m_store, &StoreClient::catalogError, this,
            whenFree([this](const QString &source, const QString &community, const QString &message) {
                if (isShown(source, community)) {
                    m_storeLoading = false;
                    m_storeUnavailable = true;
                    m_storeUnavailableReason = message;
                    m_rawCatalog.clear();
                    m_storeStatus.clear();
                    emit storeChanged();
                }
                if (source == "thunderstore" && m_checkingUpdates)
                    finishOneUpdateCheck(message);
                if (source == "thunderstore" && !m_setup.catalogSlug.isEmpty()
                    && community.compare(m_setup.catalogSlug, Qt::CaseInsensitive) == 0)
                    failSetup(message);
            }));

    connect(&m_store, &StoreClient::downloadFinished, this, whenFree([this](const QString &destPath, const QVariantMap &ctx) {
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
            if (isSetup) {
                bool ok = false;
                work(tr("Adding %1...").arg(hint.name), [&] { ok = m_deployer.installFromPath(targetGame, prof, destPath, hint, nullptr, &err); });
                QFile::remove(destPath);
                if (ok && inUse(targetGame.id, prof)) {
                    const DeployResult res = deploy(targetGame, prof, true);
                    ok = res.ok;
                    err = res.message;
                }
                refreshGame(targetGame.id);
                reloadCurrentGameState();
                emit storeChanged();
                if (ok)
                    m_setup.installed << hint.name;
                else
                    failSetup(err);
            } else if (!addMod(targetGame, prof, destPath, hint, true)) {
                m_failedDownloads << hint.name;
            }
            processDownloadQueue();
        } else if (kind == "url_mod") {
            const GameEntry *g = gameById(ctx.value("gameId").toString());
            if (!g) {
                setBusy(false);
                return;
            }
            ModEntry hint;
            hint.source = ctx.value("source", QStringLiteral("url")).toString();
            hint.sourceRef = ctx.value("url").toString();
            hint.id = ctx.value("modId").toString();
            hint.name = ctx.value("name").toString();
            hint.version = ctx.value("version").toString();
            const QString profile = ctx.value("profile").toString();
            const bool ok = addMod(*g, profile, withArchiveSuffix(destPath), hint, true);
            setBusy(false);
            if (m_collecting.runs(ctx.value("gameId").toString(), profile) && !m_fomod)
                ok ? nextFromCollection() : stopCollecting(m_statusMessage, true);
        } else if (kind == "bundle_pull") {
            setBusy(false);
            importPackFile(ctx.value("gameId").toString(), destPath, ctx.value("profile").toString());
            QFile::remove(destPath);
        }
    }));

    connect(&m_store, &StoreClient::downloadError, this, whenFree([this](const QString &, const QString &message, const QVariantMap &ctx) {
        const QString what = ctx.value("name").toString();
        const QString text = what.isEmpty() ? tr("Couldn't download the file: %1").arg(message) : tr("Couldn't download %1: %2").arg(what, message);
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
        if (ctx.value("kind").toString() == "store_pkg" && !ctx.value("isSetup").toBool())
            m_failedDownloads << ctx.value("name").toString();
        if (ctx.value("kind").toString() == "url_mod" && m_collecting.runs(ctx.value("gameId").toString(), ctx.value("profile").toString()))
            stopCollecting(text, true);
        if (ctx.value("kind").toString() == "store_pkg")
            processDownloadQueue();
        else
            setBusy(false);
    }));

    connect(&m_packSync, &PackSync::lanShareChanged, this, &Backend::syncChanged);
    connect(&m_packSync, &PackSync::lanPeerDownloaded, this, [this](const QString &peer) {
        setStatus(tr("%1 downloaded your pack.").arg(peer));
    });

    // The bar plugin and the command line change packs too.
    QDir().mkpath(m_deployer.dataRoot() + "/state");
    m_stateWatcher.addPath(m_deployer.dataRoot() + "/state");
    m_nexusSearchTimer.setSingleShot(true);
    m_nexusSearchTimer.setInterval(350);
    connect(&m_nexusSearchTimer, &QTimer::timeout, this, [this] {
        if (m_storeSource == "nexus")
            refreshStore(true);
    });
    auto *settle = new QTimer(this);
    settle->setSingleShot(true);
    settle->setInterval(150);
    connect(&m_stateWatcher, &QFileSystemWatcher::directoryChanged, settle, qOverload<>(&QTimer::start));
    connect(settle, &QTimer::timeout, this, [this, settle] {
        if (m_working)
            settle->start(); // It is Modbox itself that changes them
        else
            noticeOutsideChanges();
    });
    m_waitingTimer.setInterval(1000);
    connect(&m_waitingTimer, &QTimer::timeout, this, &Backend::deployWaiting);

    connect(this, &Backend::selectionChanged, this, &Backend::savesChanged);
    connect(&m_watch, &GameWatch::started, this, &Backend::gameExitChanged);
    connect(&m_watch, &GameWatch::ended, this, [this](const QString &gameId, int seconds, bool modded, const QDateTime &since) {
        const GameEntry *g = gameById(gameId);
        if (!g)
            return;
        const GameModState state = m_deployer.loadState(gameId);
        const ProfileEntry *pack = state.findProfile(state.activeProfile);
        m_gameExit = {{"gameId", gameId}, {"title", g->title}, {"seconds", seconds}, {"modded", modded},
                      {"quick", modded && seconds < GameWatch::kQuickSeconds}, {"inHunt", m_hunt.running() && m_hunt.gameId == gameId}};
        if (modded && seconds < GameWatch::kQuickSeconds && pack) {
            const QVariantMap hints = GameWatch::crashHints(*g, pack->mods, since);
            for (auto it = hints.cbegin(); it != hints.cend(); ++it)
                m_gameExit.insert(it.key(), it.value());
        }
        // "Launching..." is no longer true.
        if (m_statusMessage == tr("Launching %1...").arg(g->title)) {
            if (m_gameExit.value("quick").toBool())
                setStatus(tr("%1 closed %2 seconds after it started").arg(g->title).arg(seconds), true);
            else
                clearStatus();
        }
        emit gameExitChanged();
        emit savesChanged(); // The game may have saved
    });
    if (autoDiscover)
        rescanGames();
}

void Backend::noticeOutsideChanges() {
    bool changed = false;
    for (int i = 0; i < m_allGames.size(); ++i) {
        const QJsonObject before = m_allGames[i].toJson();
        refreshGame(m_allGames[i].id);
        changed = changed || m_allGames[i].toJson() != before;
    }
    const GameEntry *g = selectedGame();
    if (g && m_deployer.loadState(g->id).toJson() != m_currentState.toJson())
        reloadCurrentGameState();
    else if (changed)
        emit gamesChanged();
}

void Backend::loadSettings() {
    QFile f(m_settingsPath);
    if (!f.open(QIODevice::ReadOnly))
        return;
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner); // Modbox 0.2.0 let everyone read the Nexus key in it
    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    m_autoPatchProton = obj.value("autoPatchProton").toBool(true);
    m_nexusApiKey = obj.value("nexusApiKey").toString();
    m_lookForNewVersion = obj.value("lookForNewVersion").toBool(true);
    m_newestVersion = obj.value("newestVersion").toString();
    m_newestVersionChecked = obj.value("newestVersionChecked").toInteger();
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
        {"lookForNewVersion", m_lookForNewVersion},
        {"newestVersion", m_newestVersion},
        {"newestVersionChecked", m_newestVersionChecked},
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
            applyState(&entry, m_deployer);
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
        return m.enabled && StoreClient::loaderFamily(m).compare(loaderType, Qt::CaseInsensitive) == 0;
    });
}

// Whether the loader is there, and Proton loads it where its folder is known.
bool Backend::loaderReady(const GameEntry &game) const {
    const GameEntry *g = &game;

    const bool vanilla = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0;
    // Play with Mods writes Proton's settings again when it puts the mods back after Play Original.
    const bool protonOk = vanilla || !m_protonReport.prefixExists || m_protonReport.effectiveOverrides.isEmpty()
                          || m_protonReport.prefixPatched || m_protonReport.steamLaunchWired || m_autoPatchProton;
    auto hasLoaderInProfile = [&]() {
        return std::any_of(m_currentState.profiles.cbegin(), m_currentState.profiles.cend(), [&](const ProfileEntry &p) {
            return (vanilla || p.name == m_currentState.activeProfile) && profileHasLoader(p, g->loaderType);
        });
    };

    const UnityBuild unity = GameDiscovery::inspectUnity(g->installPath);
    if (g->loaderType == "BepInEx" && unity.nativeLinux) {
        // The Windows loader from before the game was switched to its Linux version does nothing.
        const ProfileEntry *pack = m_currentState.findProfile(vanilla && !m_currentState.lastModdedProfile.isEmpty() ? m_currentState.lastModdedProfile
                                                              : vanilla ? QStringLiteral("Default") : m_currentState.activeProfile);
        const bool inPack = pack && std::any_of(pack->mods.cbegin(), pack->mods.cend(), [](const ModEntry &m) {
            return m.enabled && m.files.contains("run_bepinex.sh"); });
        return inPack || (QFileInfo(g->installPath + "/run_bepinex.sh").isFile() && QDir(g->installPath + "/BepInEx/core").exists());
    }

    if (g->loaderType == "ReturnOfModding") { // Hell2Modding for Hades II, and the same loader by another name elsewhere
        const bool inPack = std::any_of(m_currentState.profiles.cbegin(), m_currentState.profiles.cend(), [&](const ProfileEntry &p) {
            return (vanilla || p.name == m_currentState.activeProfile) && (profileHasLoader(p, "return-of-modding") || profileHasLoader(p, "hell2modding"));
        });
        const auto byHand = [&](const QString &root) {
            return QDir(g->installPath + root).exists("ReturnOfModding") && (QFileInfo::exists(g->installPath + root + "/d3d12.dll") || QFileInfo::exists(g->installPath + root + "/version.dll"));
        };
        return inPack || byHand("/Ship") || byHand(QString());
    }

    if (g->loaderType == "BepInEx" || g->loaderType == "MelonLoader" || g->loaderType == "Lovely" || g->loaderType == "GDWeave") {
        // While mods are paused, any pack that has the loader counts.
        const bool installed = hasLoaderInProfile()
                               || (g->loaderType == "BepInEx" && QFileInfo(g->installPath + "/winhttp.dll").isFile()
                                   && QDir(g->installPath + "/BepInEx/core").exists())
                               || (g->loaderType == "MelonLoader"
                                   && (QFileInfo(g->installPath + "/version.dll").isFile()
                                       || (QFileInfo(g->installPath + "/winhttp.dll").isFile() && !QFileInfo(g->installPath + "/doorstop_config.ini").isFile()))
                                   && QDir(g->installPath + "/MelonLoader").exists())
                               || (g->loaderType == "GDWeave" && QFileInfo(g->installPath + "/winmm.dll").isFile()
                                   && QDir(g->installPath + "/GDWeave/core").exists());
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

    if (g->loaderType == "SMAPI")
        return hasLoaderInProfile() || hasSmapi(g->installPath);

    if (g->loaderType == "ME3")
        return hasLoaderInProfile();

    // If a loader (like UE4SS on an UnrealPak game) is installed, Proton still must be wired.
    if (hasLoaderInProfile() && !protonOk)
        return false;

    if (m_currentState.setupCompleted)
        return true;
    // Nothing to set up where mods go straight into the game folder.
    const ProfileEntry *active = m_currentState.findProfile(m_currentState.activeProfile);
    if (active && !active->mods.isEmpty())
        return true;
    if (g->loaderType == "UnrealPak") {
        const QString paks = Deployer::findUnrealPaksDir(g->installPath);
        return !paks.isEmpty() && QDir(g->installPath + "/" + paks + "/~mods").exists();
    }
    if (g->loaderType == "CreationEngine") {
        return QDir(g->installPath + "/" + Deployer::resolveCaseInsensitivePath(g->installPath, "Data")).exists();
    }
    if (g->loaderType == "BG3") {
        return QDir(g->installPath).exists();
    }
    return false;
}

bool Backend::needsProton(const GameEntry &game) {
    if (game.loaderType == "Recomp" || game.loaderType == "SwitchMod" || game.loaderType == "Emulator"
        || GameDiscovery::inspectUnity(game.installPath).nativeLinux)
        return false;
    if (game.loaderType == "SMAPI" && !QFileInfo::exists(game.installPath + "/.forceproton")
        && (QFileInfo(game.installPath + "/StardewValley").isFile() || QFileInfo(game.installPath + "/StardewModdingAPI").isFile()))
        return false;
    return game.isProton || !game.protonPrefix.isEmpty() || game.executable.endsWith(".exe", Qt::CaseInsensitive)
           || !QDir(game.installPath).entryList({"*.exe"}, QDir::Files).isEmpty();
}

QString Backend::unsupportedReason(const GameEntry &game) const {
    if (!GameDiscovery::flatpakMaySee(game.flatpak, m_deployer.dataRoot()))
        return tr("%1 from Flatpak can't see the mods yet. Run this in a terminal once, restart %1 and press R here:").arg(game.source);
    const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath);
    if (unity.nativeLinux && (game.loaderType == "MelonLoader" || (game.loaderType == "BepInEx" && StoreClient::bepInExFor(unity).fullName.isEmpty())))
        return tr("%1 is running its Linux version, which these mods can't load into. In Steam, open "
                  "Properties > Compatibility, force Proton, let it update, then run setup again.").arg(game.title);
    // Skyrim and its relatives keep that list in Proton's folder, which only a launcher knows.
    if (game.loaderType == "CreationEngine" && game.isCustom && game.protonPrefix.isEmpty())
        return tr("Modbox can't find the Proton folder of %1, where the game lists the mods that are turned on. Add the game to Steam, Lutris or Heroic, start it from there once and press R here.").arg(game.title);
    if (game.missingLoader.isEmpty())
        return {};
    return tr("%1 mods need %2, which Modbox can't install yet.").arg(game.title, game.missingLoader);
}

QString Backend::unsupportedCommand() const {
    const GameEntry *g = selectedGame();
    if (!g || GameDiscovery::flatpakMaySee(g->flatpak, m_deployer.dataRoot()))
        return {};
    return "flatpak override --user --filesystem=" + m_deployer.dataRoot().replace(QDir::homePath() + "/", "~/") + " " + g->flatpak;
}

QString Backend::unsupportedReason() const {
    const GameEntry *g = selectedGame();
    return g ? unsupportedReason(*g) : QString();
}

QString Backend::setupStep() const {
    const GameEntry *g = selectedGame();
    if (!g)
        return QStringLiteral("ready");
    if (g->modsBlocked)
        return QStringLiteral("blocked");
    if (!unsupportedReason(*g).isEmpty())
        return QStringLiteral("unsupported");
    if (!g->modsAvailable)
        return QStringLiteral("ready");
    if (!loaderReady(*g))
        return QStringLiteral("setup");
    // Skyrim and its relatives keep the list of mods that are turned on in Proton's folder.
    const bool listed = g->loaderType == "CreationEngine";
    const bool wired = m_protonReport.effectiveOverrides.isEmpty() || m_protonReport.prefixPatched || m_protonReport.steamLaunchWired
                       || m_currentState.launchOptionSet;
    if ((wired && !listed) || m_protonReport.prefixExists || !needsProton(*g))
        return QStringLiteral("ready");
    // Steam makes the folder on the first start; elsewhere that only helps when Modbox knows where to look.
    return listed || g->source == "Steam" || !g->protonPrefix.isEmpty() ? QStringLiteral("firstStart") : QStringLiteral("launchOption");
}

void Backend::confirmLaunchOption() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    if (QString err; !m_deployer.updateState(g->id, [](GameModState &state) { return state.launchOptionSet = true; }, &err))
        setStatus(err, true);
    reloadCurrentGameState();
}

// Proton makes a game's folder when it first starts, so look again before saying it isn't there.
void Backend::findPrefix(const QString &gameId) {
    const GameEntry *g = gameById(gameId);
    if (!g || QFileInfo::exists(g->protonPrefix + "/user.reg") || !needsProton(*g))
        return;
    for (const GameEntry &found : GameDiscovery::discoverAll(m_paths)) {
        if (found.id != gameId || found.protonPrefix.isEmpty())
            continue;
        for (GameEntry &entry : m_allGames) {
            if (entry.id == gameId) {
                entry.protonPrefix = found.protonPrefix;
                entry.isProton = true;
            }
        }
        if (selectedGameId() == gameId)
            reloadCurrentGameState();
        return;
    }
}

bool Backend::inUse(const QString &gameId, const QString &profile) const {
    return m_deployer.loadState(gameId).activeProfile == profile;
}

DeployResult Backend::deploy(const GameEntry &game, const QString &profile, bool autoPatchProton) {
    if (GameWatch::anyRunning(game)) {
        m_waitingGames.insert(game.id, QDateTime::currentMSecsSinceEpoch());
        m_waitingTimer.start();
        DeployResult later;
        later.ok = true;
        later.notice = tr("%1 is running, so this goes into the game when you quit it. Leave Modbox open until then, or click Play with Mods the next time.").arg(game.title);
        later.message = m_notice = later.notice;
        return later;
    }
    m_waitingGames.remove(game.id);
    const DeployResult res = m_deployer.deployProfile(game, profile, autoPatchProton);
    m_notice = res.notice;
    return res;
}

void Backend::deployWaiting() {
    if (m_working)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const QString &id : m_waitingGames.keys()) {
        const GameEntry *g = gameById(id);
        if (!g) {
            m_waitingGames.remove(id);
            continue;
        }
        const GameEntry game = *g;
        if (GameWatch::anyRunning(game))
            m_waitingGames.insert(id, now);
        // Wine saves its settings a few seconds after the last program closed, over any made before.
        else if (now - m_waitingGames.value(id) >= (game.isProton ? 5000 : 0)) {
            const DeployResult res = deploy(game, m_deployer.loadState(id).activeProfile, m_autoPatchProton);
            if (m_waitingGames.contains(id))
                continue; // Started again
            refreshGame(id);
            reloadCurrentGameState();
            setStatus(res.ok ? tr("%1 is closed, and your changes are in it now.").arg(game.title) : res.message, !res.ok);
        }
    }
    if (m_waitingGames.isEmpty())
        m_waitingTimer.stop();
}

bool Backend::refusedForRunning(const GameEntry &game) {
    if (!GameWatch::anyRunning(game))
        return false;
    setStatus(tr("%1 is already running.").arg(game.title), true);
    return true;
}

DeployResult Backend::undeploy(const GameEntry &game, bool unpatchProton) {
    const DeployResult res = m_deployer.undeploy(game, unpatchProton);
    m_notice = res.notice;
    return res;
}

QString Backend::addedMessage(const GameEntry &game, const QString &profile, const QString &name) const {
    if (!inUse(game.id, profile))
        return tr("Added %1 to %2. It goes into the game when you switch to that pack.").arg(name, profile == "Default" ? tr("Modded") : profile);
    if (const QString reason = unsupportedReason(game); !reason.isEmpty())
        return tr("Added %1, but it may not work. %2").arg(name, reason);
    const QString step = selectedGameId() == game.id ? setupStep() : QString();
    if (step.isEmpty())
        return tr("Added %1 to %2.").arg(name, game.title);
    if (step == "setup")
        return tr("Added %1. Now click 1-Click Mod Setup, so the game can load it.").arg(name);
    if (step == "firstStart")
        return tr("Added %1. Start the game once so Proton can set it up, quit it, then click Play with Mods.").arg(name);
    if (step == "launchOption")
        return tr("Added %1. One step is left before the game loads it: see the launch option above.").arg(name);
    return tr("Added and enabled %1 — ready to play!").arg(name);
}

QString Backend::installedFolder(const QString &gameId, const QString &profile, const QString &modId) const {
    const GameModState state = m_deployer.loadState(gameId);
    const ProfileEntry *pack = state.findProfile(profile);
    for (const ModEntry &mod : pack ? pack->mods : QList<ModEntry>()) {
        if (mod.id == modId)
            return mod.stagingPath;
    }
    return {};
}

bool Backend::addMod(const GameEntry &wanted, const QString &profile, const QString &path, const ModEntry &hint, bool remove, QString *error) {
    const GameEntry game = wanted; // wanted may live in the list that is refreshed below
    const QFileInfo fi(path);
    const QString label = tr("Adding %1...").arg(hint.name.isEmpty() ? Deployer::nameFromPath(fi) : hint.name);
    QStringList inside;
    if (fi.isFile())
        work(label, [&] { inside = FomodInstaller::listArchive(path); });
    FomodConfig parts;
    const QString kind = Deployer::partsKind(game);
    const bool inParts = fi.isDir() ? FomodInstaller::partsOf(path, kind, &parts) && !parts.steps.isEmpty() : modParts(inside, kind).size() > 1;
    const bool maybeFomod = (fi.isDir() ? !FomodInstaller::findModuleConfig(path).isEmpty() : FomodInstaller::hasFomod(inside)) || inParts;
    // An update keeps what was picked before. Adding the mod by hand asks again.
    const GameModState known = m_deployer.loadState(game.id);
    const ProfileEntry *pack = known.findProfile(profile);
    const bool isUpdate = pack && std::any_of(pack->mods.cbegin(), pack->mods.cend(), [&](const ModEntry &m) {
        return !hint.version.isEmpty() && m.id == hint.id && m.version != hint.version; });
    const bool keepChoices = isUpdate && !FomodInstaller::savedChoices(installedFolder(game.id, profile, hint.id)).isEmpty();
    if (maybeFomod && !keepChoices) {
        if (m_fomod) {
            const QString msg = tr("Finish the open mod options first.");
            setStatus(msg, true);
            if (error)
                *error = msg;
            if (remove)
                QFile::remove(path);
            return false;
        }
        if (startFomodWizard(game, profile, path, hint, remove, error))
            return true;
        if (m_statusError)
            return false;
    }
    findPrefix(game.id);
    ModEntry installed;
    QString err;
    bool ok = false;
    work(label, [&] { ok = m_deployer.installFromPath(game, profile, path, hint, &installed, &err); });
    if (remove)
        QFile::remove(path);
    // Play Original may have been pressed while this was downloading; the mod then waits in its pack.
    if (ok && inUse(game.id, profile) && !m_collecting.runs(game.id, profile)) { // A whole collection goes into the game at once
        const GameEntry now = gameById(game.id) ? *gameById(game.id) : game;
        const DeployResult res = deploy(now, profile, m_autoPatchProton);
        ok = res.ok;
        err = res.message;
    }
    refreshGame(game.id);
    reloadCurrentGameState();
    emit storeChanged();
    if (ok)
        setStatus(isUpdate ? tr("Updated %1 to version %2.").arg(installed.name, installed.version) : addedMessage(game, profile, installed.name));
    else
        setStatus(err, true);
    if (error)
        *error = err;
    return ok;
}

QString Backend::modSetupSummary() const {
    const GameEntry *g = selectedGame();
    if (!g)
        return {};
    if (g->loaderType == "Lovely")
        return tr("Installs Lovely + Steamodded, wires Proton, and links your Mods folder in one click.");
    if (g->loaderType == "BepInEx" && GameDiscovery::inspectUnity(g->installPath).nativeLinux)
        return tr("Installs BepInEx for the Linux version of this game, so it doesn't have to run through Proton.");
    if (!g->thunderstoreSlug.isEmpty())
        return tr("Automatically installs this game's required mod loader & dependencies and sets up Proton in one click.");
    if (g->loaderType == "BepInEx")
        return tr("Installs the BepInEx version this game needs and configures Proton so mods load automatically.");
    if (g->loaderType == "MelonLoader")
        return tr("Installs MelonLoader and configures Proton so mods load automatically.");
    if (g->loaderType == "GDWeave")
        return tr("Adds GDWeave, which loads this game's mods, and sets up Proton for it. GDWeave is no longer updated, and it may need more setup by hand.");
    if (g->loaderType == "CreationEngine")
        return tr("Puts each mod in the right folder and turns it on in the game's own list of mods.");
    if (g->loaderType == "SMAPI")
        return tr("Installs SMAPI, the program that loads Stardew Valley's mods.");
    if (g->loaderType == "BG3")
        return tr("Places Baldur's Gate 3 .pak mods and updates the game's own mod list automatically.");
    if (g->loaderType == "UnrealPak" || g->loaderType == "UE4SS")
        return tr("Creates the folder Unreal loads .pak mods from, so downloaded mods work when you drop them here.");
    if (Deployer::partsKind(*g) == "Cyberpunk")
        return tr("Installs RED4ext, Cyber Engine Tweaks, redscript, ArchiveXL, TweakXL and Codeware, which most mods for %1 need, and sets up Proton for them.").arg(g->title);
    if (g->loaderType == "REDengine")
        return tr("Creates the game's mods folder, so downloaded mods work when you drop them here.");
    if (g->loaderType == "ME3")
        return tr("Gets me3, which starts %1 with your mods, offline. Nothing goes into the game's folder, so Steam's Play stays the game as it came.").arg(g->title);
    return tr("This game has no standard mod loader. Modbox links the mods you drop here straight into the game folder.");
}

QVariantList Backend::mods() const {
    QVariantList out;
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!p)
        return out;
    const UnityBuild build = selectedGame() ? GameDiscovery::inspectUnity(selectedGame()->installPath) : UnityBuild();
    QHash<QString, QStringList> ownersOf; // Names of the mods that bring a file others bring too
    for (const ModEntry &m : p->mods) {
        for (const QString &file : m.conflicts)
            ownersOf[file.toLower()] << m.name;
    }
    QList<ModEntry> sorted = p->mods;
    std::sort(sorted.begin(), sorted.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });
    auto friendlyKind = [](const QString &k) {
        if (k == "unreal_pak") return QStringLiteral("Unreal .pak");
        if (k == "bepinex") return QStringLiteral("BepInEx");
        if (k == "melonloader") return QStringLiteral("MelonLoader");
        if (k == "gdweave") return QStringLiteral("GDWeave");
        if (k == "returnofmodding") return QStringLiteral("Return of Modding");
        if (k == "creation_engine") return QStringLiteral("Creation Engine");
        if (k == "smapi") return QStringLiteral("SMAPI");
        if (k == "bg3") return QStringLiteral("Baldur's Gate 3");
        if (k == "cyberpunk") return QStringLiteral("Cyberpunk 2077");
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
        map.insert("isLoader", !StoreClient::loaderFamily(m).isEmpty());
        map.insert("neededBy", neededBy(*p, m.id));
        const QList<QPair<QString, QString>> disabledDeps = disabledDependencies(*p, m);
        QStringList disabledDepIds, disabledDepNames;
        for (const auto &dep : disabledDeps) {
            disabledDepIds << dep.first;
            disabledDepNames << dep.second;
        }
        map.insert("disabledDepIds", disabledDepIds);
        map.insert("disabledDepNames", disabledDepNames);
        map.insert("disabledDepSummary", disabledDepNames.join(", "));
        QStringList overlaps;
        for (const QString &file : m.conflicts)
            overlaps << ownersOf.value(file.toLower());
        overlaps.removeDuplicates();
        overlaps.removeAll(m.name);
        map.insert("conflictSummary", overlaps.join(", "));
        const StorePackage newest = update(m, build);
        const NexusFileUpdate nexusNewest = newest.fullName.isEmpty() ? nexusUpdate(m) : NexusFileUpdate{};
        const SmapiUpdate smapiNewest = newest.fullName.isEmpty() && nexusNewest.fileId.isEmpty() ? smapiUpdate(m) : SmapiUpdate{};
        const bool hasUpdate = !newest.fullName.isEmpty() || !nexusNewest.fileId.isEmpty() || !smapiNewest.version.isEmpty();
        map.insert("updateAvailable", hasUpdate);
        map.insert("latestVersion", !newest.fullName.isEmpty()        ? newest.latestVersion
                                    : !nexusNewest.fileId.isEmpty()   ? nexusNewest.version
                                    : !smapiNewest.version.isEmpty() ? smapiNewest.version
                                                                      : m.version);
        out.append(map);
    }
    return out;
}

QStringList Backend::neededBy(const ProfileEntry &pack, const QString &modId) {
    QStringList names;
    const auto target = std::find_if(pack.mods.cbegin(), pack.mods.cend(), [&](const ModEntry &m) { return m.id.compare(modId, Qt::CaseInsensitive) == 0; });
    for (const ModEntry &m : pack.mods) {
        if (m.enabled && m.id != modId && target != pack.mods.cend() && m.needs(*target))
            names << m.name;
    }
    return names;
}

QList<QPair<QString, QString>> Backend::disabledDependencies(const ProfileEntry &pack, const ModEntry &mod) {
    QList<QPair<QString, QString>> out;
    if (!mod.enabled || mod.dependencies.isEmpty())
        return out;
    QSet<QString> seen;
    for (const ModEntry &other : pack.mods) {
        if (other.enabled || other.id == mod.id || seen.contains(other.id.toLower()))
            continue;
        if (mod.needs(other)) {
            seen.insert(other.id.toLower());
            out.append({other.id, other.name});
        }
    }
    return out;
}

QStringList Backend::manualOverrides() const {
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    return p ? p->dllOverrides : QStringList();
}

QVariantList Backend::loaderLogs() const {
    QVariantList out;
    const GameEntry *g = selectedGame();
    if (!g)
        return out;
    for (const LoaderLogEntry &e : LogReader::discoverLogs(*g))
        out.append(QVariantMap{{"label", e.label}, {"path", e.path}, {"totalBytes", e.totalBytes}});
    return out;
}

QVariantMap Backend::readLoaderLog(int index) const {
    const GameEntry *g = selectedGame();
    if (!g)
        return {};
    const QList<LoaderLogEntry> logs = LogReader::discoverLogs(*g);
    if (logs.isEmpty())
        return {};
    const int safeIdx = std::clamp(index, 0, static_cast<int>(logs.size()) - 1);
    const LoaderLogSnippet snip = LogReader::readTail(logs[safeIdx]);
    return QVariantMap{
        {"ok", snip.ok},
        {"label", snip.label},
        {"path", snip.path},
        {"text", snip.text},
        {"truncated", snip.truncated},
        {"totalBytes", snip.totalBytes},
    };
}

void Backend::copyLoaderLog(const QString &text) {
    copyText(LogReader::redactHome(text), tr("mod log"));
}

void Backend::copyModList() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p)
        return;
    QList<ModEntry> sorted;
    for (const ModEntry &m : p->mods) {
        if (!m.id.startsWith(Deployer::packSettingsPrefix()))
            sorted.append(m);
    }
    std::sort(sorted.begin(), sorted.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });
    QStringList lines;
    lines << QStringLiteral("%1 (%2)").arg(g->title, p->name == "Default" ? tr("Modded") : p->name == "Vanilla" ? tr("Original (no mods)") : p->name);
    for (const ModEntry &m : sorted) {
        lines << QStringLiteral("- [%1] %2 v%3").arg(m.enabled ? "on" : "off", m.name, m.version);
    }
    copyText(lines.join('\n'), tr("mod list"));
}

QVariantMap Backend::protonReport() const {
    QVariantMap map = m_protonReport.toVariantMap();
    // %command% is Steam's; other launchers take the variable on its own.
    const GameEntry *g = selectedGame();
    QString option = m_protonReport.steamLaunchOption;
    if (g && g->source != "Steam")
        option = option.remove("%command%").trimmed();
    map.insert("launchOption", option);
    return map;
}

QVariantList Backend::storePackages() const {
    QHash<QString, QString> installed; // Version by id
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods) {
            installed.insert(m.id.toLower(), m.version);
            // One page on Nexus can have several files, each a mod of its own here.
            if (m.source == "nexus")
                installed.insert(m.id.section('-', 0, -2).toLower(), QString());
        }
    }
    const UnityBuild build = selectedGame() ? GameDiscovery::inspectUnity(selectedGame()->installPath) : UnityBuild();

    const QList<StorePackage> filtered = StoreClient::filterAndSort(m_rawCatalog, m_storeQuery, m_storeSort);
    QVariantList out;
    const int limit = std::min<int>(filtered.size(), m_storeLimit);
    for (int i = 0; i < limit; ++i) {
        StorePackage pkg = filtered[i];
        const auto have = installed.constFind(pkg.fullName.toLower());
        pkg.installed = have != installed.cend();
        QVariantMap map = pkg.toVariantMap();
        map.insert("updateAvailable", pkg.installed && !have->isEmpty() && isNewerVersion(*have, StoreClient::installable(pkg, build).latestVersion));
        out.append(map);
    }
    return out;
}

int Backend::storeMore() const {
    return std::max<int>(0, int(StoreClient::filterAndSort(m_rawCatalog, m_storeQuery, m_storeSort).size()) - m_storeLimit);
}

void Backend::showMoreStore() {
    m_storeLimit += 80;
    emit storeChanged();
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
    m_storeLimit = 80;
    emit storeChanged();
    if (m_storeSource == "nexus")
        m_nexusSearchTimer.start(); // Nexus searches itself, so wait until the typing stops
}

void Backend::setStoreSort(const QString &sort) {
    if (m_storeSort == sort)
        return;
    m_storeSort = sort;
    m_storeLimit = 80;
    emit storeChanged();
    if (m_storeSource == "nexus")
        m_nexusSearchTimer.start();
}

QStringList Backend::configFiles() const {
    QStringList names;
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

QString Backend::newVersion() const {
    const bool newer = QVersionNumber::fromString(m_newestVersion) > QVersionNumber::fromString(QStringLiteral(MODBOX_VERSION));
    return m_lookForNewVersion && newer ? m_newestVersion : QString();
}

void Backend::setLookForNewVersion(bool enabled) {
    if (m_lookForNewVersion == enabled)
        return;
    m_lookForNewVersion = enabled;
    saveSettings();
    emit settingsChanged();
    checkForNewVersion();
}

void Backend::checkForNewVersion() {
    const qint64 now = QDateTime::currentSecsSinceEpoch(), since = now - m_newestVersionChecked;
    if (!m_lookForNewVersion || (since >= 0 && since < 24 * 60 * 60))
        return;
    QNetworkRequest req{QUrl(m_releaseUrl)};
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, now] {
        reply->deleteLater();
        static const QRegularExpression tag(QStringLiteral("^v(\\d{1,4}(?:\\.\\d{1,4}){1,3})$"));
        const QRegularExpressionMatch m = tag.match(QJsonDocument::fromJson(reply->read(1024 * 1024)).object().value("tag_name").toString());
        if (reply->error() != QNetworkReply::NoError || !m.hasMatch())
            return; // Offline, perhaps. It tries again at the next start.
        m_newestVersion = m.captured(1);
        m_newestVersionChecked = now;
        saveSettings();
        emit settingsChanged();
    });
}

void Backend::openNewVersionPage() {
    QDesktopServices::openUrl(QUrl("https://github.com/Auxxed/modbox/releases/latest"));
}

void Backend::setNexusApiKey(const QString &typed) {
    const QString key = typed.trimmed();
    if (m_nexusApiKey == key)
        return;
    m_nexusApiKey = key;
    saveSettings();
    emit settingsChanged();
    setStatus(key.trimmed().isEmpty() ? tr("Nexus key removed.") : tr("Nexus key saved."));
    if (!key.trimmed().isEmpty() && !m_linkWithoutKey.isEmpty())
        handleNxmLink(std::exchange(m_linkWithoutKey, {}));
}

void Backend::setStatus(const QString &message, bool isError) {
    m_statusMessage = message;
    // Where a file went that the player may miss goes along with whatever is said next.
    if (const QString notice = std::exchange(m_notice, {}); !notice.isEmpty() && !message.contains(notice))
        m_statusMessage += "\n" + notice;
    m_statusError = isError;
    emit statusChanged();
}

void Backend::setBusy(bool busy) {
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit statusChanged();
}

void Backend::work(const QString &label, const std::function<void()> &job) {
    if (m_working)
        return job();
    m_working = true;
    if (!label.isEmpty()) {
        m_statusMessage = label;
        m_statusError = false;
    }
    emit statusChanged();
    const std::unique_ptr<QThread> thread(QThread::create(job));
    QEventLoop loop;
    connect(thread.get(), &QThread::finished, &loop, &QEventLoop::quit);
    thread->start();
    loop.exec(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
    thread->wait(); // Also when the window was closed meanwhile: never half a job
    m_working = false;
    emit statusChanged();
    if (!m_later.isEmpty())
        QTimer::singleShot(0, this, &Backend::catchUp);
}

void Backend::catchUp() {
    while (!m_working && !m_later.isEmpty())
        m_later.takeFirst()();
}

void Backend::clearStatus() {
    m_statusMessage.clear();
    m_statusError = false;
    emit statusChanged();
}

// Which loader a game's packs bring. The game folder can't tell: the loader's files come and go with the packs.
QString Backend::loaderTypeIn(const GameModState &state, const QString &current) {
    if (current != "BepInEx" && current != "MelonLoader" && current != "GDWeave" && current != "Generic")
        return current;
    const auto brings = [](const ProfileEntry &pack) {
        QSet<QString> types;
        for (const ModEntry &m : pack.mods) {
            const QString family = m.enabled ? StoreClient::loaderFamily(m) : QString();
            if (family == "melonloader")
                types.insert(QStringLiteral("MelonLoader"));
            else if (family == "gdweave")
                types.insert(QStringLiteral("GDWeave"));
            else if (family == "bepinex")
                types.insert(QStringLiteral("BepInEx"));
        }
        return types;
    };
    QList<const ProfileEntry *> packs;
    if (const ProfileEntry *active = state.findProfile(state.activeProfile))
        packs << active;
    for (const ProfileEntry &p : state.profiles)
        packs << &p;
    for (const ProfileEntry *pack : std::as_const(packs)) {
        // A stray mod can bring the other Unity loader along, which doesn't make it this game's.
        if (const QSet<QString> types = brings(*pack); !types.isEmpty())
            return types.contains(current) ? current : *types.cbegin();
    }
    return current;
}

void Backend::applyState(GameEntry *g, const Deployer &deployer) {
    const GameModState st = deployer.loadState(g->id);
    // Mods can bring folders and programs that look like a game's own, so while they are in, the
    // folder they went into stays the game's. Not after the whole game moved elsewhere.
    const QString modded = deployer.deployedFolder(g->id);
    if (modded != g->installPath && QDir(modded).exists() && !modded.isEmpty()
        && ((modded + "/").startsWith(g->installPath + "/") || (g->installPath + "/").startsWith(modded + "/"))) {
        g->installPath = modded;
        GameDiscovery::enrichMetadata(g, true);
    }
    g->activeProfile = st.activeProfile;
    g->deployedProfile = st.deployedProfile;
    if (!st.thunderstoreSlugOverride.isEmpty()) {
        g->thunderstoreSlug = st.thunderstoreSlugOverride;
        g->loaderType = GameDiscovery::loaderTypeFor(g->loaderType, g->thunderstoreSlug);
        g->missingLoader = GameDiscovery::missingLoaderFor(*g);
        g->modsAvailable = g->missingLoader.isEmpty();
        g->modHubLabel = !g->modsAvailable ? tr("Not supported yet") : g->nexusDomain.isEmpty() ? tr("1-click mods") : tr("1-click mods + Nexus");
    }
    if (!st.nexusDomainOverride.isEmpty()) {
        g->nexusDomain = st.nexusDomainOverride;
        g->missingLoader = GameDiscovery::missingLoaderFor(*g);
        g->modsAvailable = g->missingLoader.isEmpty();
        if (!g->modsAvailable)
            g->modHubLabel = tr("Not supported yet");
        else if (g->thunderstoreSlug.isEmpty())
            g->modHubLabel = QStringLiteral("Nexus Mods");
    }
    g->loaderType = st.loaderTypeOverride.isEmpty() ? loaderTypeIn(st, g->loaderType) : st.loaderTypeOverride;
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

QList<GameEntry> Backend::gamesWithState(const DiscoveryPaths &paths, const Deployer &deployer) {
    QList<GameEntry> games = GameDiscovery::discoverAll(paths);
    for (GameEntry &g : games)
        applyState(&g, deployer);
    return games;
}

bool Backend::saveCustomGame(const DiscoveryPaths &paths, const Deployer &deployer, GameEntry *g, QString *error) {
    if (!GameDiscovery::canReadCustomGames(paths.customGamesJson, error))
        return false;
    GameDiscovery::enrichMetadata(g);
    const QString folder = QFileInfo(g->installPath).canonicalFilePath();
    const QString modded = deployer.deployedGameAt(g->installPath);
    for (const GameEntry &known : gamesWithState(paths, deployer)) {
        if (known.id == g->id)
            continue;
        // Two entries for one folder would each take the other's mod files for the game's own.
        if (known.id == modded || QFileInfo(known.installPath).canonicalFilePath() == folder) {
            *error = tr("This folder is already in the list as %1.").arg(known.title);
            return false;
        }
    }
    QList<GameEntry> custom = GameDiscovery::loadCustomGames(paths.customGamesJson);
    const auto same = std::find_if(custom.begin(), custom.end(), [&](const GameEntry &known) { return known.id == g->id; });
    if (same == custom.end()) {
        custom.append(*g);
    } else if (const QString old = QFileInfo(same->installPath).canonicalFilePath(); !old.isEmpty() && old != folder) {
        // Only a folder that is gone can have moved here. Otherwise the packs would change games.
        *error = tr("There is already a game called %1 in the list. Give this one another name.").arg(same->title);
        return false;
    } else {
        *same = *g;
    }
    if (GameDiscovery::saveCustomGames(paths.customGamesJson, custom))
        return true;
    *error = tr("Couldn't save the game list to %1.").arg(paths.customGamesJson);
    return false;
}

void Backend::rescanGames() {
    const QString prevId = selectedGame() ? selectedGame()->id : QString();
    m_allGames = gamesWithState(m_paths, m_deployer);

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
        m_storeLimit = 80;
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
    if (loadHunt(gameId)) // Another Modbox may have answered
        m_currentState = m_deployer.loadState(gameId);
    const ProfileEntry *active = m_currentState.findProfile(m_currentState.activeProfile);

    m_protonReport = ProtonBridge::inspect(*selectedGame(),
                                           active ? *active : ProfileEntry{},
                                           m_deployer.dataRoot());
    loadUpdateCatalog();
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
    // The loader's own settings are for developers, so the mods' come first.
    std::stable_partition(m_configFiles.begin(), m_configFiles.end(), [](const QString &file) { return QFileInfo(file).fileName() != "BepInEx.cfg"; });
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
    QString cleanTitle = title.trimmed();
    const QString typedPath = localPath(installPath);
    const QString cleanPath = typedPath.isEmpty() ? QString() : QDir::cleanPath(typedPath);
    if (cleanTitle.isEmpty())
        cleanTitle = QDir(cleanPath).dirName();
    if (cleanTitle.isEmpty() || cleanPath.isEmpty()) {
        setStatus(tr("Choose the game's folder first."), true);
        return false;
    }
    if (!QDir(cleanPath).exists()) {
        setStatus(tr("Folder does not exist: %1").arg(cleanPath), true);
        return false;
    }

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
    if (QString error; !saveCustomGame(m_paths, m_deployer, &g, &error)) {
        setStatus(error, true);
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
    const GameEntry *g = gameById(gameId);
    if (!g || !g->isCustom)
        return false;
    const GameEntry game = *g;
    if (QString error; !GameDiscovery::canReadCustomGames(m_paths.customGamesJson, &error)) {
        setStatus(error, true);
        return false;
    }
    // Its mods come out first: afterwards nothing in Modbox would know how.
    if (const DeployResult res = undeploy(game, true); !res.ok) {
        setStatus(res.message, true);
        return false;
    }
    QList<GameEntry> custom = GameDiscovery::loadCustomGames(m_paths.customGamesJson);
    custom.removeIf([&](const GameEntry &entry) { return entry.id == gameId; });
    if (!GameDiscovery::saveCustomGames(m_paths.customGamesJson, custom)) {
        setStatus(tr("Couldn't save the game list to %1.").arg(m_paths.customGamesJson), true);
        return false;
    }
    rescanGames();
    setStatus(tr("Removed %1 from the list. Its folder is still there, and its packs come back if you add it again.").arg(game.title));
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
    // The fields start out showing what Modbox matched; only a change is an override.
    const auto change = [&](GameModState &st) {
        if (thunderstoreSlug.trimmed() != g->thunderstoreSlug)
            st.thunderstoreSlugOverride = thunderstoreSlug.trimmed();
        if (nexusDomain.trimmed() != g->nexusDomain)
            st.nexusDomainOverride = nexusDomain.trimmed();
        if (!loaderType.trimmed().isEmpty() && loaderType.trimmed() != g->loaderType)
            st.loaderTypeOverride = loaderType.trimmed();
        st.customLaunchCommand = launchCommand.trimmed();
        return true;
    };
    if (QString err; !m_deployer.updateState(g->id, change, &err)) {
        setStatus(err, true);
        return;
    }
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
    const DeployResult res = deploy(*g, name, m_autoPatchProton);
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
    const GameEntry game = *g;
    bool made = false;
    work({}, [&] { made = m_deployer.createProfile(game.id, name, cloneFrom, &err); });
    if (!made) {
        setStatus(err, true);
        return false;
    }
    const DeployResult res = deploy(game, m_deployer.loadState(game.id).activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok)
        setStatus(res.message, true);
    else
        setStatus(tr("Made the pack %1").arg(name.trimmed()));
    return true;
}

bool Backend::renameProfile(const QString &from, const QString &to) {
    const GameEntry *g = selectedGame();
    if (!g)
        return false;
    if (m_busy) { // A download finds its pack by name
        setStatus(tr("Wait until the download is finished."), true);
        return false;
    }
    const QString gameId = g->id;
    if (QString err; !m_deployer.renameProfile(gameId, from, to, &err)) {
        setStatus(err, true);
        return false;
    }
    if (m_hunt.running() && m_hunt.gameId == gameId && m_hunt.profile.compare(from, Qt::CaseInsensitive) == 0) {
        m_hunt.profile = to.trimmed();
        saveHunt();
    }
    refreshGame(gameId);
    reloadCurrentGameState();
    setStatus(tr("Renamed %1 to %2").arg(from, to.trimmed()));
    return true;
}

void Backend::deleteProfile(const QString &name) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    if (m_busy) {
        setStatus(tr("Wait until the download is finished."), true);
        return;
    }
    const GameEntry game = *g;
    const bool wasInUse = inUse(game.id, name);
    QString err;
    if (!m_deployer.deleteProfile(game.id, name, &err)) {
        setStatus(err, true);
        return;
    }
    // Its mods must not stay behind in the game.
    DeployResult res;
    res.ok = true;
    if (wasInUse)
        res = deploy(game, m_deployer.loadState(game.id).activeProfile, m_autoPatchProton);
    refreshGame(game.id);
    reloadCurrentGameState();
    if (res.ok)
        setStatus(tr("Deleted the pack %1").arg(name));
    else
        setStatus(res.message, true);
}

void Backend::toggleMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p || refusedForHunt())
        return;
    for (const ModEntry &m : p->mods) {
        if (m.id == modId) {
            QString err;
            const bool nextEnabled = !m.enabled;
            if (!m_deployer.setModEnabled(g->id, p->name, modId, nextEnabled, &err)) {
                setStatus(err, true);
                return;
            }
            const QString name = m.name; // m and p belong to the state reloaded below
            const QStringList needing = nextEnabled ? QStringList() : neededBy(*p, modId);
            const DeployResult res = deploy(*g, p->name, m_autoPatchProton);
            reloadCurrentGameState();
            if (!res.ok)
                setStatus(res.message, true);
            else if (!needing.isEmpty())
                setStatus(tr("Turned off %1. These need it and won't work now: %2.").arg(name, needing.join(", ")), true);
            else
                setStatus(nextEnabled ? tr("Turned on %1").arg(name) : tr("Turned off %1").arg(name));
            return;
        }
    }
}

void Backend::enableMods(const QStringList &modIds) {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p || modIds.isEmpty() || refusedForHunt())
        return;
    // Also include any disabled dependencies of the mods we are turning on.
    QStringList queue = modIds;
    QSet<QString> visited;
    QList<QPair<QString, QString>> toEnable;
    while (!queue.isEmpty()) {
        const QString id = queue.takeFirst();
        if (visited.contains(id.toLower()))
            continue;
        visited.insert(id.toLower());
        for (const ModEntry &m : p->mods) {
            if (m.id.compare(id, Qt::CaseInsensitive) != 0)
                continue;
            if (!m.enabled)
                toEnable.append({m.id, m.name});
            ModEntry asEnabled = m;
            asEnabled.enabled = true;
            for (const auto &dep : disabledDependencies(*p, asEnabled)) {
                if (!visited.contains(dep.first.toLower()))
                    queue.append(dep.first);
            }
            break;
        }
    }
    if (toEnable.isEmpty())
        return;
    const QString profileName = p->name;
    QStringList turnedOnNames;
    QString err;
    for (const auto &entry : toEnable) {
        if (!m_deployer.setModEnabled(g->id, profileName, entry.first, true, &err)) {
            setStatus(err, true);
            return;
        }
        turnedOnNames << entry.second;
    }
    const DeployResult res = deploy(*g, profileName, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok)
        setStatus(res.message, true);
    else
        setStatus(tr("Turned on %1").arg(turnedOnNames.join(", ")));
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
    const DeployResult res = deploy(*g, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok || !res.notice.isEmpty())
        setStatus(res.message, !res.ok);
}

void Backend::sortLoadOrder() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !p || p->isVanilla || p->mods.size() < 2)
        return;
    const GameEntry game = *g;
    const QString profileName = p->name;
    const QString repo = LoadOrder::lootRepoFor(game);
    if (repo.isEmpty() || LoadOrder::hasFreshRules(m_deployer.dataRoot(), repo)) {
        finishSortLoadOrder(game, profileName, {});
        return;
    }
    setBusy(true);
    setStatus(tr("Downloading sorting rules for %1...").arg(game.title));
    QNetworkRequest req(QUrl(LoadOrder::lootMasterlistUrl(repo, m_lootBaseUrl)));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(15000);
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, game, profileName, locker] {
        reply->deleteLater();
        setBusy(false);
        finishSortLoadOrder(game, profileName, reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray());
    });
}

void Backend::finishSortLoadOrder(const GameEntry &game, const QString &profileName, const QByteArray &answer) {
    const GameModState st = m_deployer.loadState(game.id);
    const ProfileEntry *p = st.findProfile(profileName);
    if (!p || p->isVanilla)
        return;
    LootMasterlist rules;
    const QString repo = LoadOrder::lootRepoFor(game);
    const bool hasRules = repo.isEmpty() || LoadOrder::takeRules(m_deployer.dataRoot(), repo, answer, &rules);
    const SortResult sorted = LoadOrder::sortProfileMods(game, *p, rules);
    if (sorted.movedCount > 0) {
        QString err;
        if (!m_deployer.reorderProfileMods(game.id, profileName, sorted.orderedModIds, &err)) {
            setStatus(err, true);
            return;
        }
        const DeployResult res = deploy(game, profileName, m_autoPatchProton);
        reloadCurrentGameState();
        if (!res.ok) {
            setStatus(res.message, true);
            return;
        }
    } else {
        reloadCurrentGameState();
    }
    const QString done = sorted.movedCount == 0 ? tr("Load order is already sorted.")
                                                : tr("Sorted load order (%1 mods moved).").arg(sorted.movedCount);
    if (!sorted.warnings.isEmpty())
        setStatus(done + " " + sorted.warnings.mid(0, 3).join(' '), true);
    else if (!hasRules)
        setStatus(done + " " + tr("The rules for %1 couldn't be downloaded, so this only looked at what each mod needs. Try again later.").arg(game.title), true);
    else
        setStatus(done);
}

void Backend::removeMod(const QString &modId) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString name = modId;
    QStringList needing; // Mods in this pack that name it as something they need
    if (const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : pack->mods) {
            if (m.id == modId)
                name = m.name;
        }
        needing = neededBy(*pack, modId);
    }
    QString err;
    if (!m_deployer.removeMod(g->id, m_currentState.activeProfile, modId, &err)) {
        setStatus(err, true);
        return;
    }
    const DeployResult res = deploy(*g, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    emit storeChanged();
    if (!res.ok)
        setStatus(res.message, true);
    else if (!needing.isEmpty())
        setStatus(tr("Removed %1. These need it and won't work now: %2.").arg(name, needing.join(", ")), true);
    else
        setStatus(tr("Removed %1").arg(name));
}

bool Backend::installLocalMod(const QString &localPathOrUrl) {
    const GameEntry *g = selectedGame();
    if (!g || refusedForAntiCheat(*g))
        return false;
    const GameEntry game = *g;
    const QString input = localPath(localPathOrUrl);
    if (input.isEmpty())
        return false;
    if (isPackFile(input)) {
        importUniversalPack(input);
        return !m_statusError;
    }

    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }
    const QString profile = m_currentState.activeProfile;

    if (input.startsWith("http://") || input.startsWith("https://")) {
        setBusy(true);
        setStatus(tr("Downloading mod..."));
        const QString fileName = QFileInfo(QUrl(input).path()).fileName();
        const QString dest = childFile(m_deployer.dataRoot() + "/downloads", Deployer::sanitizeModId(fileName.isEmpty() ? QStringLiteral("download") : fileName));
        if (dest.isEmpty()) {
            setBusy(false);
            setStatus(tr("Couldn't download the file: %1").arg(fileName), true);
            return false;
        }
        m_store.downloadToFile(input, dest, {{"kind", "url_mod"}, {"url", input}, {"gameId", game.id}, {"profile", profile}});
        return true;
    }
    return addMod(game, profile, input, ModEntry{}, false);
}

void Backend::deployActiveProfile() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    const DeployResult res = deploy(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(res.message, !res.ok);
}

void Backend::undeployCurrentGame() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    const DeployResult res = undeploy(game, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(res.message, !res.ok);
}

void Backend::launchCurrentGame() {
    const GameEntry *g = selectedGame();
    if (!g || refusedForRunning(*g))
        return;
    findPrefix(QString(g->id));
    const GameEntry game = *selectedGame();
    // Before the game or a mod can change them.
    const QString savesProblem = backUpBeforePlay(game, m_currentState.activeProfile);
    const DeployResult res = deploy(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok) {
        setStatus(res.message, true);
        return;
    }

    const QString step = setupStep();
    const bool modded = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) != 0;
    const bool tellHow = modded && (step == "firstStart" || step == "launchOption");
    QString text;
    switch (startGame(game, m_currentState.activeProfile, m_deployer)) {
    case Started::Yes:
        text = tr("Launching %1...").arg(game.title);
        m_gameExit.clear();
        m_watch.watch(game, modded);
        emit gameExitChanged();
        break;
    case Started::NeedsSteam:
        setStatus(tr("Open Steam first, then click Play with Mods again."), true);
        return;
    case Started::No:
        text = tr("Mods applied for %1 — start the game from your launcher.").arg(game.title);
        break;
    }
    if (tellHow && step == "firstStart")
        text = tr("%1 starts without mods this first time, so Proton can set it up. Quit it, then click Play with Mods again.").arg(game.title);
    else if (tellHow)
        text = tr("%1 starts without mods until its launcher has the launch option from My Mods.").arg(game.title);
    if (!savesProblem.isEmpty())
        text += " " + tr("Your saves were not backed up: %1").arg(savesProblem);
    setStatus(text, (tellHow && step == "launchOption") || !savesProblem.isEmpty());
}

Backend::Started Backend::startGame(const GameEntry &game, const QString &profile, const Deployer &deployer) {
    const GameModState state = deployer.loadState(game.id);
    const ProfileEntry *pack = state.findProfile(profile);
    const QString me3 = pack && !pack->isVanilla && !Deployer::me3GameName(game).isEmpty() ? Deployer::me3Program(*pack) : QString();
    const bool onSteam = !game.appId.isEmpty() && game.source == "Steam";
    const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath);
    if (!game.customLaunchCommand.isEmpty()) {
        QProcess::startDetached("/bin/sh", {"-c", game.customLaunchCommand}, game.installPath);
    } else if (unity.nativeLinux && profile.compare("Vanilla", Qt::CaseInsensitive) != 0 && QFileInfo::exists(game.installPath + "/run_bepinex.sh")) {
        // Steam would start the game without its mods, and without Steam the game starts Steam itself.
        QProcess script;
        if (onSteam) {
            QFile pid(QDir::homePath() + "/.steam/steam.pid");
            if (pid.open(QIODevice::ReadOnly) && !QFileInfo::exists("/proc/" + QString::fromLatin1(pid.readAll()).trimmed()))
                return Started::NeedsSteam;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("SteamAppId", game.appId);
            env.insert("SteamGameId", game.appId);
            script.setProcessEnvironment(env);
        }
        script.setProgram("/bin/sh");
        script.setArguments({"./run_bepinex.sh", "./" + unity.executable});
        script.setWorkingDirectory(game.installPath);
        script.startDetached();
    } else if (!me3.isEmpty()) {
        // me3 starts the game through Steam with the mods it lists, offline unless a mod asks otherwise.
        if (onSteam) {
            QFile pid(QDir::homePath() + "/.steam/steam.pid");
            if (pid.open(QIODevice::ReadOnly) && !QFileInfo::exists("/proc/" + QString::fromLatin1(pid.readAll()).trimmed()))
                return Started::NeedsSteam;
        }
        QFile::setPermissions(me3, QFile::permissions(me3) | QFileDevice::ExeOwner | QFileDevice::ExeUser);
        const QString bin = QFileInfo(me3).absolutePath();
        QProcess::startDetached(me3, {"--windows-binaries-dir", bin + "/win64", "launch", "-p", deployer.me3ProfilePath(game.id)}, bin);
    } else if (onSteam && !QStandardPaths::findExecutable("steam").isEmpty()) {
        QProcess::startDetached("steam", {"-applaunch", game.appId});
    } else if (onSteam) {
        QProcess::startDetached("xdg-open", {"steam://rungameid/" + game.appId}); // Steam from Flatpak or Snap
    } else {
        return Started::No;
    }
    return Started::Yes;
}

void Backend::launchWithMods() {
    const GameEntry *g = selectedGame();
    const QString profile = moddedProfile();
    if (!g || refusedForRunning(*g))
        return;
    if (!profile.isEmpty()) {
        m_deployer.setActiveProfile(g->id, profile);
        reloadCurrentGameState();
    }
    launchCurrentGame();
}

void Backend::launchOriginalGame() {
    const GameEntry *g = selectedGame();
    if (!g || refusedForRunning(*g))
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
        m_store.fetchNexusCatalog(g->nexusDomain, m_storeQuery, m_storeSort);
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
    const auto unlink = [](GameModState &st) {
        st.thunderstoreSlugOverride.clear();
        return true;
    };
    if (QString err; !m_deployer.updateState(g->id, unlink, &err)) {
        setStatus(err, true);
        return;
    }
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

QNetworkReply *Backend::askNexus(const QString &path, const QString &query) {
    QUrl url(m_nexusUrl + path);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setRawHeader("apikey", m_nexusApiKey.trimmed().toUtf8());
    req.setTransferTimeout(15000);
    return m_nam.get(req);
}

void Backend::handleNxmLink(const QString &nxmUrl) {
    // Format: nxm://<domain>/mods/<modId>/files/<fileId>?key=...&expires=...
    const QUrl u(nxmUrl.trimmed());
    if (u.scheme().compare("nxm", Qt::CaseInsensitive) != 0)
        return;

    if (const NexusCollectionRef collection = NexusCollection::parseUrl(u.toString()); collection.valid) {
        const GameEntry *game = selectedGame();
        for (int i = 0; (!game || game->nexusDomain != collection.domain) && i < m_allGames.size(); ++i) {
            if (m_allGames[i].nexusDomain == collection.domain)
                game = &m_allGames[i];
        }
        if (!game || game->nexusDomain != collection.domain) {
            setStatus(tr("This mod is for %1, which isn't in your game list. Add the game first.").arg(collection.domain), true);
            return;
        }
        if (const QString id = game->id; id != selectedGameId()) {
            setGameFilter({});
            selectGameById(id);
        }
        emit collectionOffered(u.toString());
        return;
    }
    static const QRegularExpression pathRe(QStringLiteral("^/mods/(\\d+)/files/(\\d+)"));
    const QRegularExpressionMatch m = pathRe.match(u.path());
    if (!m.hasMatch()) {
        setStatus(tr("Modbox can't read this Nexus link."), true);
        return;
    }
    NexusLink link{nxmUrl, u.host().toLower(), m.captured(1), m.captured(2), {}, {}, {}};
    const QUrlQuery q(u);
    QUrlQuery query;
    for (const QString &item : {QStringLiteral("key"), QStringLiteral("expires")}) {
        if (q.hasQueryItem(item))
            query.addQueryItem(item, q.queryItemValue(item));
    }
    link.query = query.toString();

    // The game on screen first: the same one can be in the list twice.
    const auto fits = [&](const GameEntry &g) { return g.nexusDomain.compare(link.domain, Qt::CaseInsensitive) == 0; };
    const GameEntry *game = selectedGame() && fits(*selectedGame()) ? selectedGame() : nullptr;
    for (int i = 0; !game && i < m_allGames.size(); ++i) {
        if (fits(m_allGames[i]))
            game = &m_allGames[i];
    }
    if (!game) {
        setStatus(tr("This mod is for %1, which isn't in your game list. Add the game first.").arg(link.domain), true);
        return;
    }
    if (refusedForAntiCheat(*game))
        return;
    link.gameId = game->id;

    if (m_nexusApiKey.trimmed().isEmpty()) {
        m_linkWithoutKey = nxmUrl;
        setStatus(tr("Paste your Nexus API key in Share & Settings and click Save. Modbox then continues with this mod."), true);
        return;
    }

    // The collection that is coming in right now has this file on its list, so the player said yes already.
    if (m_collecting.gameId == link.gameId) {
        const GameModState state = m_deployer.loadState(link.gameId);
        const ProfileEntry *pack = state.findProfile(m_collecting.profile);
        for (const WantedFile &file : pack ? pack->wanted : QList<WantedFile>()) {
            if (file.domain == link.domain && file.modId == link.modId && file.fileId == link.fileId) {
                if (m_busy) {
                    m_collecting.keys.insert(file.key(), link.query);
                    return;
                }
                link.url = "https://www.nexusmods.com/" + link.domain + "/mods/" + link.modId;
                link.modName = file.name;
                downloadNexusFile(link, m_collecting.profile, file.key(), file.version);
                return;
            }
        }
    }

    // Any web page can open such a link, so ask before anything is installed.
    m_link = link;
    QNetworkReply *reply = askNexus("/v1/games/" + link.domain + "/mods/" + link.modId + ".json");
    connect(reply, &QNetworkReply::finished, this, [this, reply, url = link.url] {
        reply->deleteLater();
        if (m_link.url != url)
            return;
        m_link.modName = QJsonDocument::fromJson(reply->read(1024 * 1024)).object().value("name").toString().simplified().left(100);
        if (m_link.modName.isEmpty())
            m_link.modName = tr("mod %1 from Nexus").arg(m_link.modId);
        emit pendingLinkChanged();
    });
}

QVariantMap Backend::pendingLink() const {
    const GameEntry *g = gameById(m_link.gameId);
    if (m_link.modName.isEmpty() || !g)
        return {};
    return {{"gameTitle", g->title}, {"modName", m_link.modName}};
}

void Backend::dismissLink() {
    m_link = {};
    emit pendingLinkChanged();
}

void Backend::acceptLink() {
    const NexusLink link = m_link;
    dismissLink();
    const GameEntry *g = gameById(link.gameId);
    if (!g || link.modName.isEmpty())
        return;
    if (g->id != selectedGameId()) {
        setGameFilter({});
        selectGameById(link.gameId);
    }
    if (inUse(link.gameId, QStringLiteral("Vanilla"))) {
        m_deployer.setActiveProfile(link.gameId, QStringLiteral("Default"));
        refreshGame(link.gameId);
        reloadCurrentGameState();
    }
    const QString profile = m_deployer.loadState(link.gameId).activeProfile;

    downloadFromNexus(link, profile);
}

void Backend::installNexusMod(const QString &packageUrl, const QString &, const QString &name) {
    static const QRegularExpression page(QStringLiteral("^https://www\\.nexusmods\\.com/([a-z0-9]+)/mods/(\\d+)$"));
    const QRegularExpressionMatch m = page.match(packageUrl);
    const GameEntry *g = selectedGame();
    if (!g || !m.hasMatch() || refusedForAntiCheat(*g))
        return;
    NexusLink link;
    link.url = packageUrl;
    link.domain = m.captured(1);
    link.modId = m.captured(2);
    link.gameId = g->id;
    link.modName = name;
    if (m_nexusApiKey.trimmed().isEmpty()) {
        QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
        setStatus(tr("Opened %1 in your browser. Choose Manual Download there and drop the file here, or add your free Nexus key in Share & Settings.").arg(name));
        return;
    }
    if (inUse(link.gameId, QStringLiteral("Vanilla"))) {
        m_deployer.setActiveProfile(link.gameId, QStringLiteral("Default"));
        reloadCurrentGameState();
    }
    downloadFromNexus(link, m_deployer.loadState(link.gameId).activeProfile);
}

void Backend::clearNexusModFiles() {
    if (m_nexusFilesReply) {
        m_nexusFilesReply->abort();
        m_nexusFilesReply.clear();
    }
    if (m_nexusFilesLoading || !m_nexusModFiles.isEmpty() || !m_nexusFilesError.isEmpty()) {
        m_nexusFilesLoading = false;
        m_nexusModFiles.clear();
        m_nexusFilesError.clear();
        emit nexusFilesChanged();
    }
}

static QVariantList parseNexusFilesList(const QJsonArray &files) {
    struct Row {
        int rank = 0;
        qint64 uploaded = 0;
        QVariantMap map;
    };
    QList<Row> rows;
    for (const QJsonValue &v : files) {
        const QJsonObject f = v.toObject();
        const qint64 fileId = f.value("file_id").toInteger();
        if (fileId <= 0)
            continue;
        const QString cat = f.value("category_name").toString().toUpper();
        if (cat == "ARCHIVED" || cat == "OLD_VERSION" || cat == "REMOVED")
            continue;
        const bool isPrimary = f.value("is_primary").toBool();
        const int rank = cat == "MAIN" ? (isPrimary ? 4 : 3)
                         : cat == "UPDATE" ? 2
                         : cat == "OPTIONAL" ? 1 : 0;
        const QString catLabel = cat == "MAIN" ? Backend::tr("Main file")
                                 : cat == "UPDATE" ? Backend::tr("Update")
                                 : cat == "OPTIONAL" ? Backend::tr("Optional")
                                 : QString();
        const QString name = Deployer::plainText(f.value("name").toString(), 120);
        const QString version = Deployer::plainText(f.value("version").toString(), 40);
        const QString desc = Deployer::plainText(f.value("description").toString(), 400);
        rows.append({
            rank,
            f.value("uploaded_timestamp").toInteger(),
            QVariantMap{
                {"fileId", QString::number(fileId)},
                {"name", name.isEmpty() ? Deployer::plainText(f.value("file_name").toString(), 120) : name},
                {"version", version},
                {"description", desc},
                {"sizeKb", f.value("size_kb").toInteger()},
                {"categoryLabel", catLabel},
                {"isMain", cat == "MAIN"},
            },
        });
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        return a.rank != b.rank ? a.rank > b.rank : a.uploaded > b.uploaded;
    });
    QVariantList list;
    for (const Row &r : rows)
        list.append(r.map);
    return list;
}

void Backend::fetchNexusModFiles(const QString &packageUrl) {
    static const QRegularExpression page(QStringLiteral("^https://www\\.nexusmods\\.com/([a-z0-9]+)/mods/(\\d+)$"));
    const QRegularExpressionMatch m = page.match(packageUrl);
    clearNexusModFiles();
    if (!m.hasMatch() || m_nexusApiKey.trimmed().isEmpty())
        return;

    const QString domain = m.captured(1);
    const QString modId = m.captured(2);
    m_nexusFilesLoading = true;
    emit nexusFilesChanged();

    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = askNexus("/v1/games/" + domain + "/mods/" + modId + "/files.json");
    m_nexusFilesReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, locker] {
        reply->deleteLater();
        if (reply != m_nexusFilesReply || reply->error() == QNetworkReply::OperationCanceledError)
            return;
        m_nexusFilesReply.clear();
        m_nexusFilesLoading = false;
        if (reply->error() != QNetworkReply::NoError) {
            m_nexusFilesError = tr("Couldn't load the file list from Nexus Mods.");
            emit nexusFilesChanged();
            return;
        }

        const QJsonArray files = QJsonDocument::fromJson(reply->read(4 * 1024 * 1024)).object().value("files").toArray();
        m_nexusModFiles = parseNexusFilesList(files);
        if (m_nexusModFiles.isEmpty())
            m_nexusFilesError = tr("No downloadable files were listed for this mod.");
        emit nexusFilesChanged();
    });
}

QString Backend::nexusDisplayName(const QString &modName, const QString &fileName) {
    const QString mod = modName.trimmed();
    const QString file = fileName.trimmed();
    if (mod.isEmpty())
        return file;
    if (file.isEmpty() || file.compare(mod, Qt::CaseInsensitive) == 0)
        return mod;
    QString norm = file.toLower();
    norm.replace('_', ' ');
    norm.replace('-', ' ');
    norm = norm.simplified();
    static const QSet<QString> generic{
        QStringLiteral("main"), QStringLiteral("main file"), QStringLiteral("main mod"),
        QStringLiteral("core"), QStringLiteral("core file"), QStringLiteral("base"),
        QStringLiteral("base file"), QStringLiteral("default"), QStringLiteral("full"),
        QStringLiteral("installer"), QStringLiteral("standard"), QStringLiteral("fomod"),
        QStringLiteral("all in one"), QStringLiteral("aio"),
    };
    if (generic.contains(norm))
        return mod;
    if (file.startsWith(mod, Qt::CaseInsensitive)) {
        const QString tail = file.mid(mod.size()).trimmed();
        static const QRegularExpression justVersion(QStringLiteral("^[-_\\s]*(?:v)?\\d+(?:\\.\\d+)*(?:[-_a-z0-9]*)?$"),
                                                    QRegularExpression::CaseInsensitiveOption);
        if (tail.isEmpty() || justVersion.match(tail).hasMatch())
            return mod;
    }
    return QStringLiteral("%1 (%2)").arg(mod, file);
}

void Backend::installNexusModFile(const QString &packageUrl, const QString &modName, const QString &fileId, const QString &fileName) {
    static const QRegularExpression page(QStringLiteral("^https://www\\.nexusmods\\.com/([a-z0-9]+)/mods/(\\d+)$"));
    const QRegularExpressionMatch m = page.match(packageUrl);
    const GameEntry *g = selectedGame();
    if (!g || !m.hasMatch() || fileId.trimmed().isEmpty() || refusedForAntiCheat(*g))
        return;
    const QString displayName = nexusDisplayName(modName, fileName);
    NexusLink link;
    link.url = packageUrl;
    link.domain = m.captured(1);
    link.modId = m.captured(2);
    link.fileId = fileId.trimmed();
    link.gameId = g->id;
    link.modName = displayName;
    if (m_nexusApiKey.trimmed().isEmpty()) {
        QDesktopServices::openUrl(QUrl(packageUrl + "?tab=files"));
        setStatus(tr("Opened %1 in your browser. Choose Manual Download there and drop the file here, or add your free Nexus key in Share & Settings.").arg(displayName));
        return;
    }
    if (inUse(link.gameId, QStringLiteral("Vanilla"))) {
        m_deployer.setActiveProfile(link.gameId, QStringLiteral("Default"));
        reloadCurrentGameState();
    }
    downloadFromNexus(link, m_deployer.loadState(link.gameId).activeProfile);
}

void Backend::openModWebPage(const QString &url) {
    const QUrl u(url.trimmed());
    const QString host = u.host().toLower();
    if (u.scheme() != "https" || (host != "thunderstore.io" && host != "www.nexusmods.com" && host != "nexusmods.com"))
        return;
    QDesktopServices::openUrl(u);
}

void Backend::clearNexusCollection() {
    if (m_nexusCollectionReply)
        m_nexusCollectionReply->abort();
    m_nexusCollectionLoading = false;
    m_nexusCollectionError.clear();
    m_nexusCollection = {};
    emit nexusCollectionChanged();
}

void Backend::fetchNexusCollection(const QString &urlOrSlug) {
    const GameEntry *g = selectedGame();
    const NexusCollectionRef ref = NexusCollection::parseUrl(urlOrSlug, g ? g->nexusDomain : QString());
    if (m_nexusCollectionReply)
        m_nexusCollectionReply->abort();
    m_nexusCollection = {};
    if (!ref.valid) {
        m_nexusCollectionLoading = false;
        m_nexusCollectionError = tr("That doesn't look like a Nexus Mods collection link.");
        emit nexusCollectionChanged();
        return;
    }
    m_nexusCollectionLoading = true;
    m_nexusCollectionError.clear();
    emit nexusCollectionChanged();

    QNetworkRequest req(QUrl(m_nexusUrl + "/v2/graphql"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
    req.setTransferTimeout(20000);
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = m_nam.post(req, NexusCollection::question(ref));
    m_nexusCollectionReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, ref, locker] {
        reply->deleteLater();
        if (reply != m_nexusCollectionReply || reply->error() == QNetworkReply::OperationCanceledError)
            return;
        m_nexusCollectionLoading = false;
        const QByteArray body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError) {
            m_nexusCollectionError = tr("Can't reach Nexus Mods right now. Try again in a moment.");
            emit nexusCollectionChanged();
            return;
        }
        const NexusCollectionInfo parsed = NexusCollection::readAnswer(body, ref);
        if (!parsed.valid) {
            m_nexusCollectionError = tr("Couldn't find that collection on Nexus Mods.");
            emit nexusCollectionChanged();
            return;
        }
        m_nexusCollection = parsed;
        emit nexusCollectionChanged();
    });
}

QVariantMap Backend::nexusCollection() const {
    QVariantMap map = m_nexusCollection.toVariantMap();
    if (const GameEntry *g = selectedGame(); g && m_nexusCollection.valid && g->nexusDomain.compare(m_nexusCollection.domain, Qt::CaseInsensitive) != 0)
        map.insert("wrongGame", tr("This collection is for %1, not %2.").arg(m_nexusCollection.domain, g->title));
    return map;
}

void Backend::installNexusCollection(bool includeOptional) {
    const GameEntry *g = selectedGame();
    if (!g || !m_nexusCollection.valid || nexusCollection().contains("wrongGame") || refusedForAntiCheat(*g))
        return;
    if (m_nexusApiKey.trimmed().isEmpty()) {
        setStatus(tr("Add your free Nexus Mods key in Share & Settings to install a Nexus Mods collection."), true);
        return;
    }
    QList<WantedFile> wanted;
    for (const NexusCollectionInfo::File &file : std::as_const(m_nexusCollection.files)) {
        if (!file.optional || includeOptional)
            wanted << file;
    }
    if (wanted.isEmpty()) {
        setStatus(tr("This collection has no mods to install."), true);
        return;
    }

    const QString gameId = g->id, collection = m_nexusCollection.name, base = collection.left(34).trimmed();
    QString name = base, err;
    for (int n = 2; n < 100 && !Deployer::isFreeName(m_currentState, name); ++n)
        name = base + QStringLiteral(" (%1)").arg(n);
    const auto fill = [&](GameModState &state) {
        ProfileEntry *pack = state.findProfile(name);
        if (!pack)
            return false;
        pack->collection = collection;
        pack->collectionSize = int(wanted.size());
        pack->wanted = wanted;
        return true;
    };
    if (!m_deployer.createProfile(gameId, name, QString(), &err) || !m_deployer.updateState(gameId, fill, &err)
        || !m_deployer.setActiveProfile(gameId, name, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    continueCollection();
}

QVariantMap Backend::collection() const {
    const GameEntry *g = selectedGame();
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !pack || pack->wanted.isEmpty())
        return {};
    return {{"name", pack->collection}, {"size", pack->collectionSize}, {"left", int(pack->wanted.size())}, {"next", pack->wanted.first().name},
            {"elsewhere", !pack->wanted.first().url.isEmpty()}, {"running", m_collecting.runs(g->id, pack->name)}};
}

void Backend::continueCollection() {
    const GameEntry *g = selectedGame();
    if (!g || m_busy || collection().isEmpty() || refusedForAntiCheat(*g))
        return;
    if (m_nexusApiKey.trimmed().isEmpty()) {
        setStatus(tr("Add your free Nexus Mods key in Share & Settings to install a Nexus Mods collection."), true);
        return;
    }
    m_collecting = {g->id, m_currentState.activeProfile};
    emit profileStateChanged();
    nextFromCollection(true);
}

void Backend::nextFromCollection(bool asked) {
    const GameEntry *g = gameById(m_collecting.gameId);
    const GameModState state = m_deployer.loadState(m_collecting.gameId);
    const ProfileEntry *pack = state.findProfile(m_collecting.profile);
    if (!g || !pack) {
        stopCollecting(g ? QString() : tr("That game is no longer in the list."), true);
        return;
    }
    if (pack->wanted.isEmpty()) {
        stopCollecting(tr("All of %1 is in the pack %2. Click Play with Mods to start.").arg(pack->collection, pack->name), false);
        return;
    }
    const auto clicked = std::find_if(pack->wanted.cbegin(), pack->wanted.cend(), [&](const WantedFile &w) { return m_collecting.keys.contains(w.key()); });
    const WantedFile file = clicked != pack->wanted.cend() ? *clicked : pack->wanted.first();
    if (file.url.isEmpty()) {
        const NexusLink link{"https://www.nexusmods.com/" + file.domain + "/mods/" + file.modId, file.domain, file.modId, file.fileId,
                             m_collecting.keys.take(file.key()), g->id, file.name};
        downloadNexusFile(link, pack->name, file.key(), file.version);
        return;
    }
    if (!asked) { // Nobody expects a page of another site to open by itself
        stopCollecting(tr("What is left isn't on Nexus Mods. Click Continue to open the page of %1.").arg(file.name), false);
        return;
    }
    m_deployer.updateState(g->id, [&](GameModState &now) {
        ProfileEntry *p = now.findProfile(m_collecting.profile);
        return p && p->wanted.removeIf([&](const WantedFile &w) { return w.url == file.url; }) > 0;
    });
    QDesktopServices::openUrl(QUrl(file.url));
    stopCollecting(tr("Download %1 from the page that just opened and drop the file here.").arg(file.name), false);
}

// Also puts what came so far into the game.
void Backend::stopCollecting(const QString &message, bool isError) {
    const auto was = std::exchange(m_collecting, {});
    setBusy(false);
    const GameEntry *found = gameById(was.gameId);
    if (found && inUse(was.gameId, was.profile)) {
        const GameEntry game = *found;
        const GameModState state = m_deployer.loadState(game.id);
        if (const ProfileEntry *pack = state.findProfile(was.profile); pack && !pack->mods.isEmpty()) {
            if (const DeployResult res = deploy(game, was.profile, m_autoPatchProton); !res.ok) {
                reloadCurrentGameState();
                setStatus(res.message, true);
                return;
            }
        }
    }
    reloadCurrentGameState();
    if (!message.isEmpty())
        setStatus(message, isError);
}

void Backend::pauseCollection() {
    if (m_collecting.gameId.isEmpty())
        return;
    const QString message = tr("Paused. Continue whenever you like.");
    if (!m_busy) {
        stopCollecting(message, false);
        return;
    }
    m_collecting = {}; // The download that is running still gets added
    emit profileStateChanged();
    setStatus(message);
}

void Backend::skipCollectionFile() {
    const GameEntry *g = selectedGame();
    if (!g || collection().isEmpty() || (m_busy && m_collecting.runs(g->id, m_currentState.activeProfile)))
        return;
    QString err;
    if (!m_deployer.updateState(g->id, [&](GameModState &state) {
            ProfileEntry *pack = state.findProfile(m_currentState.activeProfile);
            if (!pack || pack->wanted.isEmpty())
                return false;
            pack->wanted.removeFirst();
            --pack->collectionSize;
            return true;
        }, &err)) {
        setStatus(err, true);
        return;
    }
    const bool running = m_collecting.runs(g->id, m_currentState.activeProfile);
    reloadCurrentGameState();
    if (running)
        nextFromCollection();
}

void Backend::forgetCollection() {
    const GameEntry *g = selectedGame();
    if (!g || collection().isEmpty())
        return;
    QString err;
    if (!m_deployer.updateState(g->id, [&](GameModState &state) {
            if (ProfileEntry *pack = state.findProfile(m_currentState.activeProfile))
                pack->wanted.clear();
            return true;
        }, &err))
        setStatus(err, true);
    if (m_collecting.runs(g->id, m_currentState.activeProfile))
        stopCollecting({}, false);
    else
        reloadCurrentGameState();
}

static QUrl nexusFilePage(const QString &domain, const QString &modId, const QString &fileId) {
    return QUrl("https://www.nexusmods.com/" + domain + "/mods/" + modId + "?tab=files" + (fileId.isEmpty() ? QString() : "&file_id=" + fileId + "&nmm=1"));
}

// Asks which files the mod has first: for the newest one when none was chosen, and to see whether it
// takes the place of a file that is in the pack already.
void Backend::downloadFromNexus(NexusLink link, const QString &profile) {
    setBusy(true);
    setStatus(tr("Downloading %1...").arg(link.modName));
    auto locker = std::make_shared<QEventLoopLocker>();
    const QString base = "/v1/games/" + link.domain + "/mods/" + link.modId + "/files";
    QNetworkReply *list = askNexus(base + ".json");
    connect(list, &QNetworkReply::finished, this, [this, list, link, profile, base, locker]() mutable {
        list->deleteLater();
        const QJsonObject answer = QJsonDocument::fromJson(list->readAll()).object();
        const QJsonArray files = answer.value("files").toArray();
        // Without a connection, with a wrong key or past the day's limit there is no list to choose from. Saying
        // "choose a file in your browser" would hide that; a mod Nexus won't list still gets its page.
        const int status = list->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (link.fileId.isEmpty() && (status == 0 || status == 401 || status == 429 || status >= 500)) {
            setBusy(false);
            setStatus(status == 429 ? tr("Nexus Mods only allows so many downloads a day. Try again in an hour.")
                                    : tr("Couldn't download %1: %2").arg(link.modName, list->errorString()),
                      true);
            return;
        }
        const auto idOf = [](const QJsonValue &v) { return QString::number(v.toObject().value("file_id").toInteger()); };
        if (link.fileId.isEmpty()) {
            int mainCount = 0;
            std::pair<int, qint64> best{0, 0};
            for (const QJsonValue &v : files) {
                const QJsonObject f = v.toObject();
                const QString kind = f.value("category_name").toString().toUpper();
                if (kind == "MAIN")
                    ++mainCount;
                const int rank = kind != "MAIN" ? 0 : f.value("is_primary").toBool() ? 2 : 1;
                if (const std::pair<int, qint64> score{rank, f.value("uploaded_timestamp").toInteger()}; rank > 0 && score > best) {
                    best = score;
                    link.fileId = idOf(v);
                }
            }
            if (mainCount > 1) {
                setBusy(false);
                m_nexusFilesLoading = false;
                m_nexusFilesError.clear();
                m_nexusModFiles = parseNexusFilesList(files);
                emit nexusFilesChanged();
                QVariantMap modInfo{
                    {"fullName", "nexus-" + link.domain + "-" + link.modId},
                    {"name", link.modName},
                    {"source", QStringLiteral("nexus")},
                    {"packageUrl", link.url},
                };
                for (const StorePackage &p : m_rawCatalog) {
                    if (p.packageUrl == link.url) {
                        modInfo = p.toVariantMap();
                        break;
                    }
                }
                setStatus(tr("%1 has more than one main file. Pick the one for your game.").arg(link.modName));
                emit nexusFileChoiceNeeded(modInfo);
                return;
            }
            if (link.fileId.isEmpty()) {
                setBusy(false);
                QDesktopServices::openUrl(nexusFilePage(link.domain, link.modId, link.fileId));
                setStatus(tr("Choose a file of %1 in your browser, with Mod Manager Download.").arg(link.modName));
                return;
            }
        }
        QString version;
        for (const QJsonValue &v : files) {
            if (idOf(v) == link.fileId)
                version = v.toObject().value("version").toString();
        }
        // Nexus lists which file replaced which. A mod keeps its place in the pack that way.
        const QString prefix = "nexus-" + link.domain + "-" + link.modId + "-";
        QSet<QString> earlier{link.fileId};
        const QJsonArray updates = answer.value("file_updates").toArray();
        for (qsizetype seen = 0; seen != earlier.size();) {
            seen = earlier.size();
            for (const QJsonValue &v : updates) {
                if (earlier.contains(QString::number(v.toObject().value("new_file_id").toInteger())))
                    earlier.insert(QString::number(v.toObject().value("old_file_id").toInteger()));
            }
        }
        QString id = prefix + link.fileId;
        const GameModState state = m_deployer.loadState(link.gameId);
        const ProfileEntry *pack = state.findProfile(profile);
        const bool isWanted = pack && std::any_of(pack->wanted.cbegin(), pack->wanted.cend(), [&](const WantedFile &file) { return file.key() == id; });
        if (pack && !isWanted) {
            for (const ModEntry &m : pack->mods) {
                if (m.id.startsWith(prefix) && earlier.contains(m.id.mid(prefix.size())))
                    id = m.id;
            }
        }

        downloadNexusFile(link, profile, id, version);
    });
}

void Backend::downloadNexusFile(const NexusLink &link, const QString &profile, const QString &id, const QString &version) {
    setBusy(true);
    setStatus(tr("Downloading %1...").arg(link.modName));
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = askNexus("/v1/games/" + link.domain + "/mods/" + link.modId + "/files/" + link.fileId + "/download_link.json", link.query);
    const bool collecting = m_collecting.runs(link.gameId, profile);
    connect(reply, &QNetworkReply::finished, this, [this, reply, link, profile, id, version, collecting, locker] {
        reply->deleteLater();
        if (collecting && !m_collecting.runs(link.gameId, profile)) { // Paused meanwhile
            m_collecting = {link.gameId, profile};
            stopCollecting({}, false);
            return;
        }
        const QUrl url(QJsonDocument::fromJson(reply->readAll()).array().first().toObject().value("URI").toString());
        const int answer = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (answer == 403 && link.query.isEmpty()) {
            setBusy(false); // Only paying members download without the page
            QDesktopServices::openUrl(nexusFilePage(link.domain, link.modId, link.fileId));
            setStatus(tr("Click Slow Download on the page that just opened, and %1 comes back to Modbox.").arg(link.modName));
            return;
        }
        if (reply->error() != QNetworkReply::NoError || url.isEmpty()) {
            setBusy(false);
            const QString problem = answer == 429
                ? tr("Nexus Mods only allows so many downloads a day. Try again in an hour.")
                : tr("Nexus didn't give Modbox the download of %1. Click the button on its Nexus page again. (%2)")
                      .arg(link.modName, reply->error() == QNetworkReply::NoError ? tr("empty answer") : reply->errorString());
            if (collecting)
                stopCollecting(problem, true);
            else
                setStatus(problem, true);
            return;
        }
        const QString suffix = QFileInfo(url.path()).suffix().toLower();
        const QString fileName = suffix.isEmpty() ? id : id + "." + Deployer::sanitizeModId(suffix);
        const QString dest = childFile(m_deployer.dataRoot() + "/downloads", fileName);
        if (dest.isEmpty()) {
            setBusy(false);
            const QString problem = tr("Couldn't download %1: %2").arg(link.modName, QStringLiteral("invalid path"));
            if (collecting)
                stopCollecting(problem, true);
            else
                setStatus(problem, true);
            return;
        }
        m_store.downloadToFile(url.toString(QUrl::FullyEncoded), dest,
                               {{"kind", "url_mod"}, {"url", "https://www.nexusmods.com/" + link.domain + "/mods/" + link.modId}, {"source", "nexus"},
                                {"modId", id}, {"name", link.modName}, {"version", version}, {"gameId", link.gameId}, {"profile", profile}});
    });
}

void Backend::handleDroppedUrls(const QList<QUrl> &urls) {
    const GameEntry *g = selectedGame();
    if (!g || urls.isEmpty() || refusedForAntiCheat(*g))
        return;
    QStringList failed;
    for (const QUrl &u : urls) {
        const QString path = u.isLocalFile() ? u.toLocalFile() : u.toString();
        const bool ok = installLocalMod(path);
        if (urls.size() == 1 || isPackFile(path))
            return;
        if (!ok)
            failed << QFileInfo(path).fileName() + ": " + m_statusMessage;
    }
    if (!failed.isEmpty())
        setStatus(tr("Added %1 of %2 mods. %3").arg(urls.size() - failed.size()).arg(urls.size()).arg(failed.join(' ')), true);
    else
        setStatus(addedMessage(*selectedGame(), m_currentState.activeProfile, tr("%1 mods").arg(urls.size())));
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
    if (const QString reason = unsupportedReason(*g); !reason.isEmpty()) {
        setStatus(reason, true);
        return;
    }
    const QString gameId = g->id;
    findPrefix(gameId);
    g = gameById(gameId);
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
    if (g->loaderType != "BepInEx" && g->loaderType != "MelonLoader" && g->loaderType != "GDWeave" && g->loaderType != "Generic")
        return;
    for (const StorePackage &pkg : packages) {
        const QString family = StoreClient::loaderFamily(pkg.fullName);
        const QString type = family == "melonloader" ? QStringLiteral("MelonLoader")
                             : family == "gdweave"   ? QStringLiteral("GDWeave")
                             : family == "bepinex"   ? QStringLiteral("BepInEx")
                                                     : QString();
        if (type.isEmpty() || type == g->loaderType)
            continue;
        const auto adopt = [&](GameModState &state) {
            state.loaderTypeOverride = type;
            return true;
        };
        if (m_deployer.updateState(g->id, adopt))
            refreshGame(m_setup.gameId);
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
    QList<GithubTool> fromGithub;
    if (g->loaderType == "SMAPI") {
        if (!isLinuxStardew(g->installPath)) {
            failSetup(tr("This is the Windows version of %1. Switch it to the Linux version: in Steam, open the game's Properties and turn off the compatibility tool.").arg(g->title));
            return;
        }
        if (packages.isEmpty())
            fromGithub = {*StoreClient::githubTool(QStringLiteral("Pathoschild-SMAPI"))};
    } else if (packages.isEmpty() && Deployer::partsKind(*g) == "Cyberpunk") {
        fromGithub = StoreClient::cyberpunkTools();
    } else if (packages.isEmpty() && g->loaderType == "ME3") {
        fromGithub = {*StoreClient::githubTool(QStringLiteral("me3"))};
    } else if (packages.isEmpty() && g->loaderType == "GDWeave") {
        packages = {StoreClient::gdWeavePackage()};
    } else if (packages.isEmpty() && (melon || g->loaderType == "BepInEx")) {
        packages = {melon ? StoreClient::melonLoaderFor(unity) : StoreClient::bepInExFor(unity)};
        if (packages.first().fullName.isEmpty()) {
            failSetup(tr("Modbox has no mod loader that fits this version of %1.").arg(g->title));
            return;
        }
    }
    if (!fromGithub.isEmpty()) {
        // The newest release, so that a game's update doesn't need one of Modbox first. The version
        // Modbox was tried with when GitHub can't be asked.
        setStatus(tr("Checking required mod loaders for %1...").arg(g->title));
        const QString gameId = g->id;
        fetchGithubReleases(fromGithub, [this, gameId, fromGithub](const QList<StorePackage> &newest) {
            if (m_setup.gameId != gameId)
                return;
            QList<StorePackage> chosen;
            for (qsizetype i = 0; i < fromGithub.size(); ++i) {
                StorePackage known = StoreClient::githubPackage(fromGithub[i]);
                known.downloadUrl.replace(QStringLiteral("https://github.com"), m_githubWeb);
                const StorePackage found = newest.value(i);
                chosen << (!found.fullName.isEmpty() && !isNewerVersion(found.latestVersion, known.latestVersion) ? found : known);
            }
            installSetupPackages(chosen);
        });
        return;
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

    // Play Original may have been pressed meanwhile; then the loader waits in its pack.
    const bool active = inUse(game.id, run.profile);
    if (active) {
        if (const DeployResult res = deploy(game, run.profile, true); !res.ok) {
            failSetup(res.message);
            return;
        }
    }
    m_deployer.updateState(game.id, [](GameModState &st) { return st.setupCompleted = true; });
    const GameModState state = m_deployer.loadState(game.id);

    m_setup = {};
    setBusy(false);
    refreshGame(game.id);
    reloadCurrentGameState();

    const ProfileEntry *profile = state.findProfile(run.profile);
    const ProtonReport proton = ProtonBridge::inspect(game, profile ? *profile : ProfileEntry{}, m_deployer.dataRoot());
    const QString loaders = run.installed.join(" + ");
    const bool unwired = active && needsProton(game) && !proton.effectiveOverrides.isEmpty() && !proton.prefixPatched
                         && !proton.steamLaunchWired && !state.launchOptionSet;
    if (!loaders.isEmpty() && unwired && (game.source == "Steam" || !game.protonPrefix.isEmpty()))
        setStatus(tr("%1 is installed. Now start %2 once so Proton can set it up, quit it, then click Play with Mods.").arg(loaders, game.title));
    else if (!loaders.isEmpty() && unwired)
        setStatus(tr("%1 is installed. One step is left: copy the launch option into the launcher you start %2 with.").arg(loaders, game.title));
    else if (!loaders.isEmpty() && GameDiscovery::inspectUnity(game.installPath).il2cpp)
        setStatus(tr("%1 is set up with %2. Add mods, then click Play with Mods. The first start takes a few minutes "
                     "while %2 prepares the game.").arg(game.title, loaders));
    else if (!loaders.isEmpty())
        setStatus(tr("%1 is set up with %2. Add mods, then click Play with Mods.").arg(game.title, loaders));
    else if (unreal || game.loaderType == "REDengine" || game.loaderType == "Recomp" || game.loaderType == "BG3")
        setStatus(tr("%1 is ready for mods! Drop any downloaded mod file onto Modbox.").arg(game.title));
    else
        setStatus(tr("%1 has no mod loader to install. Drop a mod onto Modbox and it goes into the game folder.").arg(game.title));
}

void Backend::installStorePackage(const QString &fullName) {
    const GameEntry *g = selectedGame();
    if (!g || refusedForAntiCheat(*g))
        return;
    const GameEntry game = *g;
    if (const QString reason = unsupportedReason(game); !reason.isEmpty()) {
        setStatus(reason, true);
        return;
    }
    if (m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0) {
        m_deployer.setActiveProfile(game.id, QStringLiteral("Default"));
        reloadCurrentGameState();
    }

    const QList<StorePackage> chain = StoreClient::resolveDependencies(m_rawCatalog, fullName);
    if (chain.isEmpty()) {
        setStatus(tr("Package not found in loaded catalog: %1").arg(fullName), true);
        return;
    }

    queueChain(game, chain, {fullName});
}

int Backend::queueChain(const GameEntry &game, const QList<StorePackage> &chain, const QStringList &wanted) {
    QSet<QString> alreadyInstalled;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods)
            alreadyInstalled.insert(m.id.toLower());
    }

    int queued = 0;
    for (const StorePackage &pkg : chain) {
        if (!wanted.contains(pkg.fullName, Qt::CaseInsensitive)
            && alreadyInstalled.contains(pkg.fullName.toLower())) {
            continue;
        }
        m_downloadQueue.append({game, m_currentState.activeProfile,
                                StoreClient::installable(pkg, GameDiscovery::inspectUnity(game.installPath))});
        ++queued;
    }
    if (queued > 0) {
        setBusy(true);
        setStatus(queued == 1 ? tr("Downloading the mod...") : tr("Downloading the mod and what it needs..."));
        processDownloadQueue();
    }
    return queued;
}

bool Backend::isNewerVersion(const QString &have, const QString &latest) {
    const auto parts = [](QString version) {
        version = version.trimmed();
        if (version.startsWith('v', Qt::CaseInsensitive))
            version.remove(0, 1);
        return version.split('.');
    };
    if (latest.trimmed().isEmpty() || have == latest)
        return false;
    const QStringList a = parts(have), b = parts(latest);
    for (qsizetype i = 0; i < std::max(a.size(), b.size()); ++i) {
        const QString left = a.value(i, "0"), right = b.value(i, "0");
        bool isNumber = false, isNumberToo = false;
        const qulonglong x = left.toULongLong(&isNumber), y = right.toULongLong(&isNumberToo);
        if (isNumber && isNumberToo ? x != y : left != right)
            return isNumber && isNumberToo ? y > x : right > left;
    }
    return false;
}

void Backend::setUpdateCatalog(const QString &community, const QList<StorePackage> &packages) {
    m_updateCommunity = community.toLower();
    m_updateCatalog = packages;
    m_updateIndex.clear();
    for (qsizetype i = 0; i < packages.size(); ++i)
        m_updateIndex.insert(packages[i].fullName.toLower(), i);
}

// What was downloaded last, so known updates show without asking Thunderstore for each game.
void Backend::loadUpdateCatalog() {
    const GameEntry *g = selectedGame();
    const QString community = g ? g->thunderstoreSlug.toLower() : QString();
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (community == m_updateCommunity || !pack || pack->mods.isEmpty())
        return; // Reading it takes a moment for the biggest games, so only for a pack with mods
    const QString cachePath = childFile(m_deployer.dataRoot() + "/cache", "thunderstore-" + community + ".json");
    QFile cached(cachePath);
    setUpdateCatalog(community, !cachePath.isEmpty() && !community.isEmpty() && cached.open(QIODevice::ReadOnly) ? StoreClient::parseThunderstoreCatalog(cached.readAll())
                                                                                                                 : QList<StorePackage>());
}

bool Backend::nexusFileIdentity(const ModEntry &mod, QString *domainOut, QString *modIdOut, QString *fileIdOut) {
    static const QRegularExpression idRx(QStringLiteral("^nexus-([a-z0-9_]+)-([0-9]+)-([0-9]+)$"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = idRx.match(mod.id);
    if (!m.hasMatch())
        return false;
    if (domainOut)
        *domainOut = m.captured(1).toLower();
    if (modIdOut)
        *modIdOut = m.captured(2);
    if (fileIdOut)
        *fileIdOut = m.captured(3);
    return true;
}

Backend::NexusFileUpdate Backend::findNexusReplacement(const QJsonObject &filesAnswer,
                                                       const QString &installedFileId,
                                                       const QString &installedVersion) {
    if (installedFileId.trimmed().isEmpty() || installedVersion.trimmed().isEmpty())
        return {};
    struct FileMeta {
        QString fileId;
        QString name;
        QString version;
        QString category;
        qint64 uploaded = 0;
    };
    QHash<QString, FileMeta> byId;
    for (const QJsonValue &v : filesAnswer.value("files").toArray()) {
        const QJsonObject f = v.toObject();
        const QString fid = QString::number(f.value("file_id").toInteger());
        if (fid == "0" || fid.isEmpty())
            continue;
        byId.insert(fid, FileMeta{
                             fid,
                             f.value("name").toString().trimmed(),
                             f.value("version").toString().trimmed(),
                             f.value("category_name").toString().toUpper(),
                             f.value("uploaded_timestamp").toInteger(),
                         });
    }
    QHash<QString, QStringList> nextOf;
    for (const QJsonValue &v : filesAnswer.value("file_updates").toArray()) {
        const QJsonObject u = v.toObject();
        const QString oldId = QString::number(u.value("old_file_id").toInteger());
        const QString newId = QString::number(u.value("new_file_id").toInteger());
        if (oldId != "0" && newId != "0" && oldId != newId)
            nextOf[oldId].append(newId);
    }
    if (!nextOf.contains(installedFileId))
        return {};

    // Walk forward along file_updates only, guarding against cycles.
    QSet<QString> visited{installedFileId};
    QStringList queue = nextOf.value(installedFileId);
    FileMeta best;
    while (!queue.isEmpty()) {
        const QString cur = queue.takeFirst();
        if (visited.contains(cur))
            continue;
        visited.insert(cur);
        for (const QString &nxt : nextOf.value(cur)) {
            if (!visited.contains(nxt))
                queue.append(nxt);
        }
        const auto it = byId.constFind(cur);
        if (it == byId.cend())
            continue;
        const FileMeta &cand = it.value();
        if (cand.category == "ARCHIVED" || cand.category == "OLD_VERSION" || cand.category == "REMOVED")
            continue;
        if (!isNewerVersion(installedVersion, cand.version))
            continue;
        if (best.fileId.isEmpty()
            || isNewerVersion(best.version, cand.version)
            || (!isNewerVersion(cand.version, best.version) && cand.uploaded > best.uploaded)) {
            best = cand;
        }
    }
    if (best.fileId.isEmpty())
        return {};
    return NexusFileUpdate{best.fileId, best.version, best.name};
}

Backend::NexusFileUpdate Backend::nexusUpdate(const ModEntry &mod) const {
    const auto it = m_nexusUpdates.constFind(mod.id.toLower());
    if (it == m_nexusUpdates.cend())
        return {};
    if (mod.version.trimmed().isEmpty() || !isNewerVersion(mod.version, it.value().version))
        return {};
    return it.value();
}

StorePackage Backend::update(const ModEntry &mod, const UnityBuild &build) const {
    if (StorePackage fromGithub = githubUpdate(mod); !fromGithub.fullName.isEmpty())
        return fromGithub;
    const GameEntry *g = selectedGame();
    const qsizetype at = m_updateIndex.value(mod.id.toLower(), -1);
    if (at < 0 || !g || m_updateCommunity != g->thunderstoreSlug.toLower())
        return {};
    const StorePackage newest = StoreClient::installable(m_updateCatalog[at], build);
    return isNewerVersion(mod.version, newest.latestVersion) ? newest : StorePackage();
}

void Backend::fetchGithubReleases(const QList<GithubTool> &tools, std::function<void(const QList<StorePackage> &)> done) {
    struct Run {
        QList<StorePackage> found;
        qsizetype left = 0;
        std::function<void(const QList<StorePackage> &)> done;
    };
    auto run = std::make_shared<Run>(Run{QList<StorePackage>(tools.size()), tools.size(), std::move(done)});
    if (tools.isEmpty()) {
        run->done({});
        return;
    }
    for (qsizetype i = 0; i < tools.size(); ++i) {
        QNetworkRequest req(QUrl(m_githubApi + "/repos/" + tools[i].repo + "/releases/latest"));
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
        req.setRawHeader("Accept", "application/vnd.github+json");
        req.setTransferTimeout(15000);
        QNetworkReply *reply = m_nam.get(req);
        connect(reply, &QNetworkReply::finished, this, [reply, run, i, tool = tools[i], web = m_githubWeb] {
            reply->deleteLater();
            if (reply->error() == QNetworkReply::NoError)
                run->found[i] = StoreClient::githubPackage(tool, reply->read(1024 * 1024), web);
            if (--run->left == 0)
                run->done(run->found);
        });
    }
}

// Also under the id it had before 0.5.0, such as "red4ext-1.32.1".
static const GithubTool *githubToolFor(const ModEntry &mod) {
    const GithubTool *tool = StoreClient::githubTool(mod.id);
    return tool ? tool : StoreClient::githubTool(Deployer::readFileName(mod.id).id());
}

StorePackage Backend::githubUpdate(const ModEntry &mod) const {
    const GithubTool *tool = githubToolFor(mod);
    if (!tool || m_githubUpdatesGame != selectedGameId())
        return {};
    StorePackage newest = m_githubUpdates.value(tool->id.toLower());
    if (newest.fullName.isEmpty() || !isNewerVersion(mod.version, newest.latestVersion))
        return {};
    newest.fullName = mod.id; // It keeps its place in the pack
    return newest;
}

SmapiUpdate Backend::smapiUpdate(const ModEntry &mod) const {
    if (m_smapiUpdatesGame.isEmpty() || m_smapiUpdatesGame != selectedGameId())
        return {};
    for (const QString &id : mod.provides) {
        const SmapiUpdate newer = m_smapiUpdates.value(id.toLower());
        if (!newer.version.isEmpty() && isNewerVersion(mod.version, newer.version))
            return newer;
    }
    return {};
}

bool Backend::canCheckUpdates() const {
    const GameEntry *g = selectedGame();
    if (!g)
        return false;
    if (!g->thunderstoreSlug.isEmpty())
        return true;
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!pack)
        return false;
    if (g->loaderType == "SMAPI" && std::any_of(pack->mods.cbegin(), pack->mods.cend(), [](const ModEntry &m) { return !m.provides.isEmpty() && !githubToolFor(m); }))
        return true;
    return std::any_of(pack->mods.cbegin(), pack->mods.cend(), [](const ModEntry &m) { return nexusFileIdentity(m) || githubToolFor(m); });
}

int Backend::outdatedModCount() const {
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!pack || !selectedGame())
        return 0;
    const UnityBuild build = GameDiscovery::inspectUnity(selectedGame()->installPath);
    return int(std::count_if(pack->mods.cbegin(), pack->mods.cend(),
                             [&](const ModEntry &m) { return !update(m, build).fullName.isEmpty() || !nexusUpdate(m).fileId.isEmpty() || !smapiUpdate(m).version.isEmpty(); }));
}

void Backend::finishOneUpdateCheck(const QString &error) {
    if (!m_checkingUpdates)
        return;
    if (!error.isEmpty())
        m_updateCheckErrors << error;
    if (--m_pendingUpdateChecks > 0)
        return;
    m_checkingUpdates = false;
    m_pendingUpdateChecks = 0;
    emit profileStateChanged();
    if (m_updateCheckGame != selectedGameId()) { // The answer is about a game that isn't on the screen any more
        clearStatus();
        return;
    }
    const int count = outdatedModCount();
    if (count == 0 && !m_updateCheckErrors.isEmpty()) {
        setStatus(m_updateCheckErrors.first(), true);
        return;
    }
    setStatus(count == 0 ? tr("All mods are up to date.") : count == 1 ? tr("There is an update for one mod.")
                                                                       : tr("There are updates for %1 mods.").arg(count));
}

void Backend::checkNextNexusUpdateGroup(quint64 generation) {
    if (generation != m_nexusUpdateGen)
        return;
    if (m_nexusUpdateQueue.isEmpty()) {
        finishOneUpdateCheck();
        return;
    }
    const NexusUpdateGroup group = m_nexusUpdateQueue.takeFirst();
    auto locker = std::make_shared<QEventLoopLocker>();
    QNetworkReply *reply = askNexus("/v1/games/" + group.domain + "/mods/" + group.modId + "/files.json");
    m_nexusUpdateReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, group, generation, locker] {
        reply->deleteLater();
        if (generation != m_nexusUpdateGen || reply->error() == QNetworkReply::OperationCanceledError)
            return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 401 || status == 403) {
            m_nexusUpdateQueue.clear();
            finishOneUpdateCheck(tr("Your Nexus Mods key didn't work. Check it in Share & Settings."));
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            m_nexusUpdateQueue.clear();
            finishOneUpdateCheck(tr("Can't reach Nexus Mods right now. Try again in a moment."));
            return;
        }
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        if (!answer.value("files").isArray()) { // Not an answer, so it doesn't say that everything is up to date
            m_nexusUpdateQueue.clear();
            finishOneUpdateCheck(tr("Can't reach Nexus Mods right now. Try again in a moment."));
            return;
        }
        for (const NexusUpdateTarget &t : group.mods) {
            const NexusFileUpdate found = findNexusReplacement(answer, t.installedFileId, t.installedVersion);
            if (!found.fileId.isEmpty())
                m_nexusUpdates.insert(t.modIdKey, found);
            else
                m_nexusUpdates.remove(t.modIdKey);
        }
        checkNextNexusUpdateGroup(generation);
    });
}

void Backend::checkModUpdates() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const bool checkTs = !g->thunderstoreSlug.isEmpty();
    QList<NexusUpdateGroup> nexusGroups;
    QHash<QString, qsizetype> groupIdx;
    QList<GithubTool> tools;
    QList<SmapiMod> smapiMods; // Stardew Valley: SMAPI's own server knows about mods from everywhere
    QString smapiVersion = QStringLiteral("4.0.0");
    if (const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : pack->mods) {
            if (const GithubTool *tool = githubToolFor(m)) {
                tools << *tool;
                if (tool->id == "Pathoschild-SMAPI" && !m.version.isEmpty())
                    smapiVersion = m.version;
                continue;
            }
            if (g->loaderType == "SMAPI" && !m.provides.isEmpty() && !m.stagingPath.isEmpty())
                smapiMods << smapiModsIn(m.stagingPath);
            QString domain, modId, fileId;
            if (!nexusFileIdentity(m, &domain, &modId, &fileId))
                continue;
            const QString gKey = domain + "/" + modId;
            qsizetype idx = groupIdx.value(gKey, -1);
            if (idx < 0) {
                idx = nexusGroups.size();
                groupIdx.insert(gKey, idx);
                nexusGroups.append(NexusUpdateGroup{domain, modId, {}});
            }
            nexusGroups[idx].mods.append(NexusUpdateTarget{m.id.toLower(), fileId, m.version});
        }
    }
    if (!checkTs && nexusGroups.isEmpty() && tools.isEmpty() && smapiMods.isEmpty()) {
        setStatus(tr("Modbox can only check for updates of mods from Thunderstore or Nexus Mods."));
        return;
    }
    const bool hasKey = !m_nexusApiKey.trimmed().isEmpty();
    if (!checkTs && !hasKey && tools.isEmpty() && smapiMods.isEmpty()) {
        setStatus(tr("Add your free Nexus Mods key in Share & Settings to check Nexus Mods for updates."));
        return;
    }
    const bool checkNexus = !nexusGroups.isEmpty() && hasKey;
    if (m_nexusUpdateReply)
        m_nexusUpdateReply->abort();
    const quint64 gen = ++m_nexusUpdateGen;
    m_nexusUpdateQueue = checkNexus ? nexusGroups : QList<NexusUpdateGroup>{};
    m_checkingUpdates = true;
    m_updateCheckGame = g->id;
    m_pendingUpdateChecks = (checkTs ? 1 : 0) + (checkNexus ? 1 : 0) + (tools.isEmpty() ? 0 : 1) + (smapiMods.isEmpty() ? 0 : 1);
    m_updateCheckErrors.clear();
    setStatus(tr("Looking for updates..."));
    if (!tools.isEmpty()) {
        fetchGithubReleases(tools, [this, gen, gameId = g->id](const QList<StorePackage> &newest) {
            if (gen != m_nexusUpdateGen)
                return;
            m_githubUpdates.clear();
            m_githubUpdatesGame = gameId;
            for (const StorePackage &pkg : newest) {
                if (!pkg.fullName.isEmpty())
                    m_githubUpdates.insert(pkg.fullName.toLower(), pkg);
            }
            finishOneUpdateCheck(m_githubUpdates.isEmpty() ? tr("Can't reach GitHub right now. Try again in a moment.") : QString());
        });
    }
    if (!smapiMods.isEmpty()) {
        QNetworkRequest req(QUrl(m_smapiApi + "/v" + smapiVersion + "/mods"));
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(20000);
        QNetworkReply *reply = m_nam.post(req, smapiUpdateQuestion(smapiMods, smapiVersion));
        connect(reply, &QNetworkReply::finished, this, [this, reply, gen, gameId = g->id] {
            reply->deleteLater();
            if (gen != m_nexusUpdateGen)
                return;
            bool understood = false;
            const QHash<QString, SmapiUpdate> found = readSmapiUpdates(reply->error() == QNetworkReply::NoError ? reply->read(4 * 1024 * 1024) : QByteArray(), &understood);
            if (understood) {
                m_smapiUpdates = found;
                m_smapiUpdatesGame = gameId;
            }
            finishOneUpdateCheck(understood ? QString() : tr("Can't reach SMAPI's update server right now. Try again in a moment."));
        });
    }
    if (checkTs)
        m_store.fetchThunderstoreCatalog(g->thunderstoreSlug, true);
    if (checkNexus)
        checkNextNexusUpdateGroup(gen);
}

void Backend::updateMods(const QStringList &ids) {
    const GameEntry *g = selectedGame();
    if (!g || ids.isEmpty() || refusedForAntiCheat(*g))
        return;
    const GameEntry game = *g;
    QList<StorePackage> chain;
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    for (const QString &id : ids) {
        StorePackage fromGithub;
        for (const ModEntry &m : pack ? pack->mods : QList<ModEntry>()) {
            if (m.id.compare(id, Qt::CaseInsensitive) == 0)
                fromGithub = githubUpdate(m);
        }
        if (!fromGithub.fullName.isEmpty()) {
            chain << fromGithub;
            continue;
        }
        for (const StorePackage &pkg : StoreClient::resolveDependencies(m_updateCatalog, id)) { // A new version can need more
            if (std::none_of(chain.cbegin(), chain.cend(), [&](const StorePackage &p) { return p.fullName == pkg.fullName; }))
                chain << pkg;
        }
    }
    if (queueChain(game, chain, ids) > 0)
        setStatus(ids.size() == 1 ? tr("Updating one mod...") : tr("Updating %1 mods...").arg(ids.size()));
}

void Backend::updateMod(const QString &modId) {
    const ProfileEntry *current = m_currentState.findProfile(m_currentState.activeProfile);
    const bool fromGithub = current && std::any_of(current->mods.cbegin(), current->mods.cend(), [&](const ModEntry &m) {
        return m.id.compare(modId, Qt::CaseInsensitive) == 0 && !githubUpdate(m).fullName.isEmpty();
    });
    if (m_updateIndex.contains(modId.toLower()) || fromGithub) {
        updateMods({modId});
        return;
    }
    const GameEntry *g = selectedGame();
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !pack || refusedForAntiCheat(*g))
        return;
    for (const ModEntry &m : pack->mods) {
        if (m.id.compare(modId, Qt::CaseInsensitive) != 0)
            continue;
        const NexusFileUpdate upd = nexusUpdate(m);
        QString domain, nexusId;
        if (upd.fileId.isEmpty() || !nexusFileIdentity(m, &domain, &nexusId)) {
            updateFromSmapiAnswer(*g, m);
            return;
        }
        NexusLink link;
        link.url = QStringLiteral("https://www.nexusmods.com/%1/mods/%2").arg(domain, nexusId);
        link.domain = domain;
        link.modId = nexusId;
        link.fileId = upd.fileId;
        link.gameId = g->id;
        link.modName = m.name;
        downloadFromNexus(link, m_currentState.activeProfile);
        return;
    }
}

// A Bethesda game's script extender: whether it is there, and whether Modbox can get it by itself.
QVariantMap Backend::scriptExtender() const {
    const GameEntry *g = selectedGame();
    const ScriptExtender *extender = g ? Deployer::scriptExtenderFor(*g) : nullptr;
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!extender || !pack || pack->isVanilla)
        return {};
    bool present = std::any_of(pack->mods.cbegin(), pack->mods.cend(), [&](const ModEntry &m) {
        return m.enabled && m.files.contains(extender->loader, Qt::CaseInsensitive);
    });
    const QFileInfo byHand(g->installPath + "/" + Deployer::resolveCaseInsensitivePath(g->installPath, extender->loader));
    present = present || (byHand.isFile() && !byHand.isSymLink());
    return {{"name", extender->name}, {"present", present}, {"automatic", !extender->githubTool.isEmpty()}, {"startsFromSteam", !extender->launcher.isEmpty()}};
}

void Backend::addScriptExtender() {
    const GameEntry *g = selectedGame();
    const ScriptExtender *extender = g ? Deployer::scriptExtenderFor(*g) : nullptr;
    if (!extender || refusedForAntiCheat(*g))
        return;
    const GithubTool *tool = extender->githubTool.isEmpty() ? nullptr : StoreClient::githubTool(extender->githubTool);
    if (!tool) {
        QDesktopServices::openUrl(QUrl(extender->page));
        setStatus(tr("Download %1 on the page that just opened. Mod Manager Download sends it straight to Modbox, or drop the downloaded file on this window.").arg(extender->name));
        return;
    }
    setBusy(true);
    setStatus(tr("Downloading %1...").arg(extender->name));
    fetchGithubReleases({*tool}, [this, gameId = g->id, tool](const QList<StorePackage> &newest) {
        const GameEntry *game = selectedGame();
        StorePackage pkg = newest.value(0);
        if (pkg.fullName.isEmpty()) { // The version Modbox was tried with
            pkg = StoreClient::githubPackage(*tool);
            pkg.downloadUrl.replace(QStringLiteral("https://github.com"), m_githubWeb);
        }
        if (!game || game->id != gameId || queueChain(*game, {pkg}, {pkg.fullName}) == 0)
            setBusy(false);
    });
}

// SMAPI's server says where a newer version is: on Nexus it comes straight in with a key, anywhere else
// the page opens, and what is downloaded there takes the old one's place.
void Backend::updateFromSmapiAnswer(const GameEntry &game, const ModEntry &mod) {
    const SmapiUpdate newer = smapiUpdate(mod);
    if (newer.version.isEmpty() || newer.url.isEmpty())
        return;
    static const QRegularExpression onNexus(QStringLiteral("^https?://(?:www\\.)?nexusmods\\.com/stardewvalley/mods/(\\d+)/?$"), QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch found = onNexus.match(newer.url); found.hasMatch() && !m_nexusApiKey.trimmed().isEmpty()) {
        NexusLink link;
        link.url = newer.url;
        link.domain = QStringLiteral("stardewvalley");
        link.modId = found.captured(1);
        link.gameId = game.id;
        link.modName = mod.name;
        downloadFromNexus(link, m_currentState.activeProfile);
        return;
    }
    QDesktopServices::openUrl(QUrl(newer.url));
    setStatus(tr("The new version of %1 is on the page that just opened. Download it there, and it takes the old one's place.").arg(mod.name));
}

void Backend::updateAllMods() {
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!pack || !selectedGame())
        return;
    const UnityBuild build = GameDiscovery::inspectUnity(selectedGame()->installPath);
    QStringList tsIds;
    QStringList nexusIds;
    for (const ModEntry &m : pack->mods) {
        if (!update(m, build).fullName.isEmpty())
            tsIds << m.id;
        else if (!nexusUpdate(m).fileId.isEmpty() || !smapiUpdate(m).version.isEmpty())
            nexusIds << m.id;
    }
    if (tsIds.isEmpty() && nexusIds.isEmpty()) {
        setStatus(tr("All mods are up to date."));
        return;
    }
    if (!tsIds.isEmpty()) {
        updateMods(tsIds);
        m_updatesLeft = m_downloading && !nexusIds.isEmpty(); // Said when these are in
    }
    else if (nexusIds.size() == 1)
        updateMod(nexusIds.first());
    else
        setStatus(tr("Update Nexus Mods one at a time using each mod's Update button."));
}

void Backend::processDownloadQueue() {
    if (m_downloading)
        return;
    if (m_downloadQueue.isEmpty()) {
        const bool updatesLeft = std::exchange(m_updatesLeft, false);
        if (const QStringList failed = std::exchange(m_failedDownloads, {}); !failed.isEmpty())
            setStatus(tr("Couldn't add %1. Mods that need it won't work until you add it again.").arg(failed.join(", ")), true);
        else if (updatesLeft && !m_fomod)
            setStatus(tr("Update Nexus Mods one at a time using each mod's Update button."));
        if (!m_setup.gameId.isEmpty() && m_setup.catalogSlug.isEmpty())
            finishSetup();
        else
            setBusy(!m_setup.gameId.isEmpty());
        return;
    }
    m_downloading = true;
    const QueuedDownload job = m_downloadQueue.takeFirst();
    const QString dest = childFile(m_deployer.dataRoot() + "/downloads", Deployer::sanitizeModId(job.pkg.fullName + "-" + job.pkg.latestVersion) + ".zip");
    if (dest.isEmpty()) {
        m_failedDownloads << job.pkg.name;
        m_downloading = false;
        processDownloadQueue();
        return;
    }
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
        setStatus(tr("Proton hasn't set this game up yet. Start the game once first."), true);
        return;
    }
    QString err;
    if (Deployer::isRunning(*g, &err)) {
        setStatus(err, true);
        return;
    }
    if (!ProtonBridge::patchUserReg(m_protonReport.userRegPath, g->id, m_protonReport.effectiveOverrides, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Proton is set up for mods."));
}

void Backend::unpatchProtonPrefix() {
    const GameEntry *g = selectedGame();
    if (!g || !m_protonReport.prefixExists)
        return;
    QString err;
    if (Deployer::isRunning(*g, &err)) {
        setStatus(err, true);
        return;
    }
    if (!ProtonBridge::unpatchUserReg(m_protonReport.userRegPath, g->id, &err, m_protonReport.effectiveOverrides)) {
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
    const auto add = [&](GameModState &st) {
        ProfileEntry *p = st.findProfile(st.activeProfile);
        if (p && !p->dllOverrides.contains(normalized))
            p->dllOverrides << normalized;
        return p != nullptr;
    };
    if (QString err; !m_deployer.updateState(g->id, add, &err)) {
        setStatus(err, true);
        return;
    }
    reloadCurrentGameState();
    setStatus(tr("Added DLL override %1").arg(normalized));
}

void Backend::removeManualDllOverride(const QString &dllOverride) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const GameEntry game = *g;
    QString profile;
    const auto take = [&](GameModState &st) {
        ProfileEntry *p = st.findProfile(st.activeProfile);
        if (!p || p->dllOverrides.removeAll(dllOverride) == 0)
            return false;
        profile = p->name;
        return true;
    };
    if (QString err; !m_deployer.updateState(game.id, take, &err)) {
        if (!err.isEmpty())
            setStatus(err, true);
        return;
    }
    // Applying the pack also takes the entry out of the prefix.
    const DeployResult res = deploy(game, profile, m_autoPatchProton);
    reloadCurrentGameState();
    setStatus(res.ok ? tr("Removed DLL override %1").arg(dllOverride) : res.message, !res.ok);
}

void Backend::updateConfigValue(const QString &section, const QString &key, const QString &value) {
    if (m_selectedConfigIndex < 0 || m_selectedConfigIndex >= m_configFiles.size())
        return;
    // What the mod says it takes: a value outside it is often read as the default, or stops the mod.
    for (const ConfigField &f : std::as_const(m_configFields)) {
        if (f.section == section && f.key == key) {
            if (const QString why = f.refusal(value); !why.isEmpty()) {
                setStatus(why, true);
                emit configChanged(); // The editor shows the value in the file again
                return;
            }
            break;
        }
    }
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
    const QString dest = childFile(m_deployer.dataRoot() + "/packs", Deployer::sanitizeModId(g->id + "-" + p->name) + ".modbox.zip");
    if (dest.isEmpty()) {
        setStatus(tr("Couldn't write the pack: %1").arg(g->title), true);
        return {};
    }
    QString err;
    const GameEntry game = *g;
    const ProfileEntry pack = *p;
    bool saved = false;
    work(tr("Saving the pack..."), [&] { saved = PackSync::exportUniversalBundleZip(game, pack, m_deployer, dest, &err); });
    if (!saved) {
        setStatus(err, true);
        return {};
    }
    m_lastBundlePath = dest;
    emit syncChanged();
    return dest;
}

void Backend::exportUniversalPack() {
    if (const QString path = savePackFile(); !path.isEmpty())
        setStatus(tr("Pack saved to %1").arg(path));
}

void Backend::openPacksFolder() {
    const QString folder = m_deployer.dataRoot() + "/packs";
    QDir().mkpath(folder);
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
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
    input = localPath(input);

    if (input.startsWith("http://") || input.startsWith("https://")) {
        setBusy(true);
        setStatus(tr("Getting your friend's pack..."));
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
    const GameEntry game = run->game = *g;
    QString err;
    bool ok = false;
    work(tr("Reading the pack..."), [&] { ok = PackSync::readPack(game, path, m_deployer.dataRoot(), &run->pack, &err, m_thunderstoreUrl); });
    if (!ok) {
        setStatus(err, true);
        return;
    }
    if (const QString reason = PackSync::refusal(game, run->pack, m_deployer.dataRoot(), m_communities); !reason.isEmpty()) {
        setStatus(reason, true);
        return;
    }
    run->previousProfile = m_deployer.loadState(game.id).activeProfile;
    work(tr("Reading the pack..."), [&] { ok = PackSync::installPack(game, profileName, run->pack, m_deployer, &run->install, &err); });
    if (!ok) {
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
    bool ok = false;
    if (!archivePath.isEmpty())
        work({}, [&] { ok = PackSync::installDownloaded(m_pack->game, m_pack->install.profileName, mod, archivePath, m_deployer); });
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
        // Nothing arrived, so don't leave an empty pack behind for every attempt. The user may have
        // put mods of their own into it meanwhile; then it stays.
        const GameModState state = m_deployer.loadState(game.id);
        const ProfileEntry *made = state.findProfile(done.profileName);
        if (made && made->mods.isEmpty()) {
            if (state.activeProfile == done.profileName)
                m_deployer.setActiveProfile(game.id, run->previousProfile);
            m_deployer.deleteProfile(game.id, done.profileName);
        }
        refreshGame(game.id);
        reloadCurrentGameState();
        setBusy(m_downloading || !m_downloadQueue.isEmpty());
        setStatus(tr("None of the mods in this pack could be installed: %1. Check your internet connection and try again.")
                      .arg(list(done.failed)), true);
        return;
    }

    int settings = 0;
    work({}, [&] { settings = PackSync::finishPack(game, done.profileName, run->pack, m_deployer); });
    // The user may have picked another pack while this one was downloading; then it waits its turn.
    const bool active = m_deployer.loadState(game.id).activeProfile == done.profileName;
    DeployResult res;
    if (active)
        res = deploy(game, done.profileName, m_autoPatchProton);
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
        setStatus(tr("Stopped sharing."));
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
    if (QHostAddress(QUrl(url).host()).isLoopback()) {
        m_packSync.stopLanShare();
        setStatus(tr("This PC isn't connected to a network, so friends can't reach it. Connect first, or save a pack file instead."), true);
        return;
    }
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(url);
    setStatus(tr("Sharing this pack. The link is copied: %1").arg(url));
}

QVariantMap Backend::inspectModConflicts(const QString &modId) const {
    const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile);
    if (!p)
        return {};

    QList<const ModEntry *> enabled;
    const ModEntry *target = nullptr;
    for (const ModEntry &m : p->mods) {
        if (!m.enabled || m.id.startsWith(Deployer::packSettingsPrefix()))
            continue;
        enabled.append(&m);
        if (m.id == modId)
            target = &m;
    }
    if (!target)
        return {};

    std::sort(enabled.begin(), enabled.end(), [](const ModEntry *a, const ModEntry *b) {
        return a->priority < b->priority;
    });

    // Preserve priority order: last mod in list for each file path is the winner.
    QHash<QString, QList<const ModEntry *>> ownersByPath;
    for (const ModEntry *m : enabled) {
        for (const QString &f : m->files)
            ownersByPath[f.toLower()].append(m);
    }

    QVariantList items;
    int winCount = 0;
    int loseCount = 0;
    QSet<QString> seenPaths;
    for (const QString &f : target->conflicts) {
        const QString key = f.toLower();
        if (seenPaths.contains(key))
            continue;
        seenPaths.insert(key);
        const QList<const ModEntry *> owners = ownersByPath.value(key);
        if (owners.size() < 2)
            continue;
        const ModEntry *winner = owners.last();
        const bool isWinner = (winner->id == target->id);
        if (isWinner)
            ++winCount;
        else
            ++loseCount;

        QVariantList others;
        for (const ModEntry *o : owners) {
            if (o->id == target->id)
                continue;
            others.append(QVariantMap{
                {"id", o->id},
                {"name", o->name},
                {"wins", o->id == winner->id},
            });
        }
        items.append(QVariantMap{
            {"path", f},
            {"winnerId", winner->id},
            {"winnerName", winner->name},
            {"isWinner", isWinner},
            {"others", others},
        });
    }

    return QVariantMap{
        {"modId", target->id},
        {"modName", target->name},
        {"winCount", winCount},
        {"loseCount", loseCount},
        {"items", items},
    };
}

bool Backend::resolveConflictWinner(const QString &winnerModId, const QString &loserModId) {
    const GameEntry *g = selectedGame();
    if (!g || winnerModId.isEmpty() || loserModId.isEmpty() || winnerModId == loserModId)
        return false;
    const GameEntry game = *g;
    QString winnerName = winnerModId;
    QString loserName = loserModId;
    if (const ProfileEntry *p = m_currentState.findProfile(m_currentState.activeProfile)) {
        for (const ModEntry &m : p->mods) {
            if (m.id == winnerModId)
                winnerName = m.name;
            else if (m.id == loserModId)
                loserName = m.name;
        }
    }
    QString err;
    if (!m_deployer.setModAfter(game.id, m_currentState.activeProfile, winnerModId, loserModId, &err)) {
        setStatus(err, true);
        return false;
    }
    const DeployResult res = deploy(game, m_currentState.activeProfile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok) {
        setStatus(res.message, true);
        return false;
    }
    setStatus(tr("%1 now takes priority over %2.").arg(winnerName, loserName));
    return true;
}

bool Backend::startFomodWizard(const GameEntry &game,
                               const QString &profile,
                               const QString &path,
                               const ModEntry &hint,
                               bool remove,
                               QString *error) {
    auto session = std::make_unique<FomodSession>();
    session->game = game;
    session->profile = profile;
    session->hint = hint;
    session->sourcePath = path;
    session->removeSource = remove;

    QDir().mkpath(m_deployer.dataRoot() + "/staging");
    session->tempDir = std::make_unique<QTemporaryDir>(m_deployer.dataRoot() + "/staging/.fomod-XXXXXX");
    if (!session->tempDir->isValid()) {
        const QString msg = tr("Couldn't prepare a temporary folder for the mod options.");
        setStatus(msg, true);
        if (error)
            *error = msg;
        if (remove)
            QFile::remove(path);
        return false;
    }

    QString extractDir;
    const QFileInfo fi(path);
    if (fi.isDir()) {
        extractDir = path;
    } else {
        extractDir = session->tempDir->filePath("src");
        QString err;
        bool unpacked = false;
        work({}, [&] { unpacked = Deployer::extractArchive(path, extractDir, &err); });
        if (!unpacked) {
            setStatus(err, true);
            if (error)
                *error = err;
            if (remove)
                QFile::remove(path);
            return false;
        }
    }

    QString err;
    const bool isParts = FomodInstaller::findModuleConfig(extractDir).isEmpty() && FomodInstaller::partsOf(extractDir, Deployer::partsKind(game), &session->config);
    if (!isParts && !FomodInstaller::parse(extractDir, &session->config, &err)) {
        setStatus(err, true);
        if (error)
            *error = err;
        if (remove)
            QFile::remove(path);
        return false;
    }

    // If the FOMOD has no interactive steps, fall back to automatic assembly in Deployer::installFromPath.
    if (session->config.steps.isEmpty())
        return false;

    // Start from what was picked for this mod the last time.
    const QString baseName = hint.name.isEmpty() ? Deployer::nameFromPath(fi) : hint.name;
    const QString modId = Deployer::sanitizeModId(!hint.id.isEmpty() ? hint.id : hint.name.isEmpty() ? Deployer::readFileName(fi).id() : hint.name);
    session->config.fileState = m_deployer.fileStates(game, profile, modId);
    const QString before = installedFolder(game.id, profile, modId);
    session->selections = FomodInstaller::applySavedChoices(session->config, before.isEmpty() ? QJsonObject() : FomodInstaller::savedChoices(before));
    session->visibleStepCursor = 0;

    const QString displayName = !session->config.moduleName.isEmpty() ? session->config.moduleName : baseName;
    m_fomod = std::move(session);
    emit fomodChanged();
    setStatus(tr("Choose options for %1.").arg(displayName));
    return true;
}

QVariantMap Backend::fomodState() const {
    if (!m_fomod)
        return {};
    const FomodConfig &cfg = m_fomod->config;
    const QList<int> vis = FomodInstaller::visibleSteps(cfg, m_fomod->selections);
    if (vis.isEmpty()) {
        return QVariantMap{
            {"moduleName", cfg.moduleName},
            {"moduleImage", FomodInstaller::resolveImagePath(cfg, cfg.moduleImage)},
            {"gameTitle", m_fomod->game.title},
            {"stepIndex", 0},
            {"stepCount", 0},
            {"stepName", QString()},
            {"canGoBack", false},
            {"canGoNext", true},
            {"isLastStep", true},
            {"validationError", QString()},
            {"groups", QVariantList{}},
        };
    }

    const int cursor = std::clamp(m_fomod->visibleStepCursor, 0, static_cast<int>(vis.size()) - 1);
    const int stepIdx = vis[cursor];
    const FomodStep &step = cfg.steps[stepIdx];
    const QList<QSet<int>> &stepSel = m_fomod->selections[stepIdx];
    const QHash<QString, QString> flags = FomodInstaller::computeFlags(cfg, m_fomod->selections, stepIdx);

    auto groupHint = [](const QString &type) {
        if (type.compare("SelectExactlyOne", Qt::CaseInsensitive) == 0)
            return tr("Pick one");
        if (type.compare("SelectAtMostOne", Qt::CaseInsensitive) == 0)
            return tr("Pick up to one");
        if (type.compare("SelectAtLeastOne", Qt::CaseInsensitive) == 0)
            return tr("Pick at least one");
        if (type.compare("SelectAll", Qt::CaseInsensitive) == 0)
            return tr("All included");
        return tr("Optional");
    };

    QVariantList groupsList;
    for (int g = 0; g < step.groups.size(); ++g) {
        const FomodGroup &group = step.groups[g];
        const QSet<int> chosen = g < stepSel.size() ? stepSel[g] : QSet<int>{};
        QVariantList pluginsList;
        for (int p = 0; p < group.plugins.size(); ++p) {
            const FomodPlugin &pl = group.plugins[p];
            const QString type = FomodInstaller::typeOf(cfg, pl, flags);
            const bool isReq = group.type.compare("SelectAll", Qt::CaseInsensitive) == 0
                               || type.compare("Required", Qt::CaseInsensitive) == 0;
            const bool isRec = type.compare("Recommended", Qt::CaseInsensitive) == 0;
            pluginsList.append(QVariantMap{
                {"index", p},
                {"name", pl.name},
                {"description", pl.description},
                {"imagePath", FomodInstaller::resolveImagePath(cfg, pl.imagePath)},
                {"selected", chosen.contains(p)},
                {"required", isReq},
                {"recommended", isRec},
                {"usable", isReq || type.compare("NotUsable", Qt::CaseInsensitive) != 0},
            });
        }
        groupsList.append(QVariantMap{
            {"index", g},
            {"name", cfg.isParts ? tr("This mod comes in parts. Which ones do you want?") : group.name},
            {"type", group.type},
            {"typeHint", groupHint(group.type)},
            {"plugins", pluginsList},
        });
    }

    QString validationError;
    const bool valid = FomodInstaller::isStepValid(step, stepSel, &validationError);
    return QVariantMap{
        {"moduleName", cfg.moduleName.isEmpty() ? Deployer::nameFromPath(QFileInfo(m_fomod->sourcePath)) : cfg.moduleName},
        {"moduleImage", FomodInstaller::resolveImagePath(cfg, cfg.moduleImage)},
        {"gameTitle", m_fomod->game.title},
        {"stepIndex", cursor},
        {"stepCount", vis.size()},
        {"stepName", step.name},
        {"canGoBack", cursor > 0},
        {"canGoNext", valid},
        {"isLastStep", cursor >= vis.size() - 1},
        {"validationError", validationError},
        {"groups", groupsList},
    };
}

void Backend::setFomodOption(int groupIndex, int pluginIndex, bool selected) {
    if (!m_fomod)
        return;
    const QList<int> vis = FomodInstaller::visibleSteps(m_fomod->config, m_fomod->selections);
    if (vis.isEmpty())
        return;
    const int cursor = std::clamp(m_fomod->visibleStepCursor, 0, static_cast<int>(vis.size()) - 1);
    const int stepIdx = vis[cursor];
    const FomodStep &step = m_fomod->config.steps[stepIdx];
    if (groupIndex < 0 || groupIndex >= step.groups.size())
        return;
    const FomodGroup &group = step.groups[groupIndex];
    if (pluginIndex < 0 || pluginIndex >= group.plugins.size())
        return;

    const QString type = FomodInstaller::typeOf(m_fomod->config, group.plugins[pluginIndex],
                                                FomodInstaller::computeFlags(m_fomod->config, m_fomod->selections, stepIdx));
    if (selected && type.compare("NotUsable", Qt::CaseInsensitive) == 0)
        return;
    QSet<int> &chosen = m_fomod->selections[stepIdx][groupIndex];
    const QString &gt = group.type;
    if (gt.compare("SelectAll", Qt::CaseInsensitive) == 0) {
        for (int i = 0; i < group.plugins.size(); ++i)
            chosen.insert(i);
    } else if (gt.compare("SelectExactlyOne", Qt::CaseInsensitive) == 0) {
        chosen.clear();
        chosen.insert(pluginIndex);
    } else if (gt.compare("SelectAtMostOne", Qt::CaseInsensitive) == 0) {
        chosen.clear();
        if (selected)
            chosen.insert(pluginIndex);
    } else {
        const bool isRequired = type.compare("Required", Qt::CaseInsensitive) == 0;
        if (selected || isRequired)
            chosen.insert(pluginIndex);
        else
            chosen.remove(pluginIndex);
    }

    const QList<int> afterVis = FomodInstaller::visibleSteps(m_fomod->config, m_fomod->selections);
    if (!afterVis.isEmpty())
        m_fomod->visibleStepCursor = std::clamp(m_fomod->visibleStepCursor, 0, static_cast<int>(afterVis.size()) - 1);
    emit fomodChanged();
}

void Backend::fomodNext() {
    if (!m_fomod)
        return;
    const QList<int> vis = FomodInstaller::visibleSteps(m_fomod->config, m_fomod->selections);
    if (vis.isEmpty())
        return;
    const int cursor = std::clamp(m_fomod->visibleStepCursor, 0, static_cast<int>(vis.size()) - 1);
    if (!FomodInstaller::isStepValid(m_fomod->config.steps[vis[cursor]], m_fomod->selections[vis[cursor]]))
        return;
    if (cursor + 1 < vis.size()) {
        m_fomod->visibleStepCursor = cursor + 1;
        emit fomodChanged();
    }
}

void Backend::fomodBack() {
    if (!m_fomod || m_fomod->visibleStepCursor <= 0)
        return;
    --m_fomod->visibleStepCursor;
    emit fomodChanged();
}

void Backend::confirmFomodInstall() {
    if (!m_fomod)
        return;
    const QList<int> vis = FomodInstaller::visibleSteps(m_fomod->config, m_fomod->selections);
    for (int s : vis) {
        QString reason;
        if (!FomodInstaller::isStepValid(m_fomod->config.steps[s], m_fomod->selections[s], &reason)) {
            setStatus(reason, true);
            return;
        }
    }

    std::unique_ptr<FomodSession> session = std::move(m_fomod);
    emit fomodChanged();

    const QString assembled = session->tempDir->filePath("assembled");
    QString err;
    QStringList missing;
    const QString label = tr("Adding %1...").arg(session->hint.name.isEmpty() ? session->config.moduleName : session->hint.name);
    bool isAssembled = false;
    work(label, [&] { isAssembled = FomodInstaller::assemble(session->config, session->selections, assembled, &err, &missing); });
    if (!isAssembled) {
        if (session->removeSource)
            QFile::remove(session->sourcePath);
        setStatus(err, true);
        return;
    }

    const QFileInfo srcFi(session->sourcePath);
    ModEntry hint = session->hint;
    const Deployer::FileName fromName = Deployer::readFileName(srcFi);
    const QString fallbackName = fromName.name;
    if (hint.id.isEmpty())
        hint.id = hint.name.isEmpty() ? fromName.id() : Deployer::sanitizeModId(hint.name);
    if (hint.name.isEmpty())
        hint.name = !session->config.moduleName.isEmpty() ? session->config.moduleName : fallbackName;
    if (hint.author.isEmpty() && !session->config.moduleAuthor.isEmpty())
        hint.author = session->config.moduleAuthor;
    if (hint.version.isEmpty())
        hint.version = !session->config.moduleVersion.isEmpty() ? session->config.moduleVersion : fromName.version;
    if (hint.description.isEmpty() && !session->config.moduleDescription.isEmpty())
        hint.description = session->config.moduleDescription;
    if (srcFi.isFile() && hint.sha256.isEmpty())
        work(label, [&] { hint.sha256 = Deployer::sha256File(session->sourcePath); });

    const GameEntry game = session->game;
    const QString profile = session->profile;
    findPrefix(game.id);
    const GameModState before = m_deployer.loadState(game.id);
    const ProfileEntry *pack = before.findProfile(profile);
    const bool isUpdate = pack && std::any_of(pack->mods.cbegin(), pack->mods.cend(), [&](const ModEntry &m) {
        return !hint.version.isEmpty() && m.id == hint.id && m.version != hint.version;
    });

    ModEntry installed;
    bool ok = false;
    work(label, [&] { ok = m_deployer.installFromPath(game, profile, assembled, hint, &installed, &err); });
    if (ok) {
        FomodInstaller::saveChoices(installed.stagingPath, FomodInstaller::serializeChoices(session->config, session->selections));
    }
    if (session->removeSource)
        QFile::remove(session->sourcePath);

    if (ok && inUse(game.id, profile) && !m_collecting.runs(game.id, profile)) { // A whole collection goes into the game at once
        const GameEntry now = gameById(game.id) ? *gameById(game.id) : game;
        const DeployResult res = deploy(now, profile, m_autoPatchProton);
        ok = res.ok;
        err = res.message;
    }
    if (ok && !missing.isEmpty())
        m_notice += (m_notice.isEmpty() ? "" : "\n")
                    + tr("%1 is missing files that its options mention, such as %2. The download may be incomplete.").arg(installed.name, missing.first());
    refreshGame(game.id);
    reloadCurrentGameState();
    emit storeChanged();
    if (ok)
        setStatus(isUpdate ? tr("Updated %1 to version %2.").arg(installed.name, installed.version) : addedMessage(game, profile, installed.name));
    else
        setStatus(err, true);
    if (m_collecting.runs(game.id, profile))
        ok ? nextFromCollection() : stopCollecting(err, true);
}

void Backend::cancelFomodInstall() {
    if (!m_fomod)
        return;
    std::unique_ptr<FomodSession> session = std::move(m_fomod);
    const QString name = !session->config.moduleName.isEmpty()
                             ? session->config.moduleName
                             : Deployer::nameFromPath(QFileInfo(session->sourcePath));
    if (session->removeSource)
        QFile::remove(session->sourcePath);
    emit fomodChanged();
    setStatus(tr("Cancelled adding %1.").arg(name));
    if (m_collecting.runs(session->game.id, session->profile))
        stopCollecting(m_statusMessage, false);
}

// Saves ----------------------------------------------------------------------------------------

QString Backend::backUpBeforePlay(const GameEntry &game, const QString &pack) {
    QString error;
    const QString packName = pack.compare("Vanilla", Qt::CaseInsensitive) == 0 ? QString() : pack;
    SaveGames::Result result{};
    work(tr("Copying your saves..."), [&] { result = m_saves.backUp(game, m_paths.steamRoot, "play", packName, nullptr, &error); });
    if (result == SaveGames::Result::Failed)
        return error;
    emit savesChanged();
    return {};
}

QVariantList Backend::saveBackups() const {
    QVariantList out;
    if (const GameEntry *g = selectedGame()) {
        for (const SaveBackup &b : m_saves.list(g->id))
            out << b.toVariantMap();
    }
    return out;
}

QVariantList Backend::saveFolders() const {
    QVariantList out;
    if (const GameEntry *g = selectedGame()) {
        for (const SaveFolder &f : SaveGames::locate(*g, m_paths.steamRoot))
            out << QVariantMap{{"key", f.key}, {"label", f.label}, {"path", LogReader::redactHome(f.path)}};
    }
    return out;
}

void Backend::backUpSaves() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    QString error;
    SaveBackup made;
    const QString pack = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0 ? QString() : m_currentState.activeProfile;
    const GameEntry game = *g;
    SaveGames::Result result{};
    work(tr("Copying your saves..."), [&] { result = m_saves.backUp(game, m_paths.steamRoot, "hand", pack, &made, &error); });
    switch (result) {
    case SaveGames::Result::Made:
        setStatus(tr("Backed up %Ln saved files of %1.", nullptr, made.files).arg(game.title));
        break;
    case SaveGames::Result::Unchanged:
        setStatus(tr("Nothing changed since the last backup of %1's saves.").arg(game.title));
        break;
    case SaveGames::Result::NothingFound:
        setStatus(tr("Modbox found no saves of %1. Play it once and save, or it keeps them where Modbox doesn't look.").arg(game.title), true);
        break;
    case SaveGames::Result::Failed:
        setStatus(error, true);
        break;
    }
    emit savesChanged();
}

void Backend::restoreSaves(const QString &backupId) {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    if (GameWatch::anyRunning(*g)) {
        setStatus(tr("Quit %1 first: it would write over the saves Modbox puts back.").arg(g->title), true);
        return;
    }
    QString error;
    const QString pack = m_currentState.activeProfile.compare("Vanilla", Qt::CaseInsensitive) == 0 ? QString() : m_currentState.activeProfile;
    const GameEntry game = *g;
    bool restored = false;
    work(tr("Copying your saves..."), [&] { restored = m_saves.restore(game, m_paths.steamRoot, backupId, pack, &error); });
    if (!restored)
        setStatus(error, true);
    else
        setStatus(tr("Your saves of %1 are back as they were. The ones from just now are kept as a backup too.").arg(game.title));
    emit savesChanged();
}

void Backend::openSaveFolder() {
    const GameEntry *g = selectedGame();
    if (!g)
        return;
    const QList<SaveFolder> folders = SaveGames::locate(*g, m_paths.steamRoot);
    if (!folders.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(folders.first().path));
}

// Finding the mod that breaks a game -------------------------------------------------------------

QString Backend::huntPath(const QString &gameId) const {
    return m_deployer.dataRoot() + "/hunts/" + Deployer::sanitizeModId(gameId) + ".json";
}

bool Backend::loadHunt(const QString &gameId) {
    m_hunt = ModHunt();
    bool changed = false;
    QFile f(huntPath(gameId));
    if (f.open(QIODevice::ReadOnly) && f.size() < 1024 * 1024) {
        ModHunt h = ModHunt::fromJson(QJsonDocument::fromJson(f.readAll()).object());
        const ProfileEntry *pack = m_currentState.findProfile(h.profile);
        if (h.gameId == gameId && pack && h.fit(*pack)) {
            m_hunt = h;
        } else if (h.gameId != gameId || !pack) {
            QFile::remove(huntPath(gameId)); // Its pack is gone
        } else {
            // The mod it was after was removed. That ends it, and what it turned off comes back on.
            changed = m_deployer.updateState(gameId, [&](GameModState &state) {
                ProfileEntry *hunted = state.findProfile(h.profile);
                if (!hunted)
                    return false;
                for (ModEntry &m : hunted->mods)
                    m.enabled = m.enabled || h.original.contains(m.id);
                Deployer::recomputeConflicts(hunted);
                return true;
            });
            if (changed) {
                QFile::remove(huntPath(gameId));
                if (const GameEntry *g = gameById(gameId); g && m_currentState.activeProfile == h.profile) {
                    if (const DeployResult res = deploy(*g, h.profile, m_autoPatchProton); !res.ok)
                        m_notice = res.message;
                }
                if (!h.original.isEmpty())
                    m_notice += (m_notice.isEmpty() ? "" : "\n") + tr("The mods that were off to find the broken one are on again.");
            }
        }
    }
    emit huntChanged();
    return changed;
}

// The search decides which mods are on, test by test: a change in between would mislead it.
bool Backend::refusedForHunt() {
    if (!m_hunt.running() || m_hunt.gameId != selectedGameId() || m_hunt.profile != m_currentState.activeProfile)
        return false;
    setStatus(tr("While Modbox looks for the broken mod, it turns mods on and off. Stop looking first."), true);
    return true;
}

void Backend::saveHunt() {
    if (!m_hunt.running())
        return;
    QDir().mkpath(m_deployer.dataRoot() + "/hunts");
    QSaveFile out(huntPath(m_hunt.gameId));
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(m_hunt.toJson()).toJson(QJsonDocument::Compact));
        out.commit();
    }
}

bool Backend::applyHunt(const QStringList &on, QString *error) {
    const GameEntry *g = gameById(m_hunt.gameId);
    if (!g) {
        if (error)
            *error = tr("That game is no longer in the list.");
        return false;
    }
    const GameEntry game = *g;
    const QString profile = m_hunt.profile;
    const QSet<QString> wanted(on.cbegin(), on.cend());
    const bool changed = m_deployer.updateState(game.id, [&](GameModState &state) {
        ProfileEntry *pack = state.findProfile(profile);
        if (!pack)
            return false;
        for (ModEntry &m : pack->mods) {
            if (m_hunt.original.contains(m.id)) // Not what was added since
                m.enabled = wanted.contains(m.id);
        }
        Deployer::recomputeConflicts(pack);
        state.activeProfile = profile;
        state.lastModdedProfile = profile;
        return true;
    }, error);
    if (!changed)
        return false;
    const DeployResult res = deploy(game, profile, m_autoPatchProton);
    reloadCurrentGameState();
    if (!res.ok && error)
        *error = res.message;
    return res.ok;
}

// The mod and those among these that can't run without it, one through another.
static QStringList huntDependents(const ProfileEntry &pack, const QString &modId, const QStringList &among) {
    QStringList gone{modId};
    for (bool more = true; more;) {
        more = false;
        for (const ModEntry &m : pack.mods) {
            if (gone.contains(m.id) || !among.contains(m.id))
                continue;
            for (const ModEntry &dep : pack.mods) {
                const bool loader = !StoreClient::loaderFamily(dep).isEmpty() && !ModHunt::isBase(m);
                if (gone.contains(dep.id) && (m.needs(dep) || loader)) {
                    gone << m.id;
                    more = true;
                    break;
                }
            }
        }
    }
    return gone;
}

QVariantMap Backend::hunt() const {
    const GameEntry *g = selectedGame();
    if (!g || !m_hunt.running() || m_hunt.gameId != g->id)
        return {};
    const ProfileEntry *pack = m_currentState.findProfile(m_hunt.profile);
    QHash<QString, QString> names;
    if (pack) {
        for (const ModEntry &m : pack->mods)
            names.insert(m.id, m.name);
    }
    const auto named = [&](const QStringList &ids) {
        QStringList out;
        for (const QString &id : ids)
            out << names.value(id, id);
        return out;
    };
    QVariantMap out{{"running", true},
                    {"profile", m_hunt.profile},
                    {"test", m_hunt.step + 1},
                    {"testsLeft", m_hunt.testsLeft()},
                    {"total", m_hunt.total},
                    {"suspects", m_hunt.suspects.size()},
                    {"testing", named(m_hunt.testing)},
                    {"onCount", m_hunt.onNow().size()},
                    {"offCount", m_hunt.original.size() - m_hunt.onNow().size()}};
    if (const QString found = m_hunt.found(); !found.isEmpty()) {
        out.insert("foundId", found);
        out.insert("found", names.value(found, found));
        QStringList needing = pack ? huntDependents(*pack, found, m_hunt.original) : QStringList();
        needing.removeAll(found);
        out.insert("neededBy", named(needing));
    }
    return out;
}

void Backend::startHunt() {
    const GameEntry *g = selectedGame();
    const ProfileEntry *pack = m_currentState.findProfile(m_currentState.activeProfile);
    if (!g || !pack || pack->isVanilla)
        return;
    if (m_hunt.running()) { // One at a time: this one still knows which mods to turn back on
        setStatus(tr("Modbox is still looking for the broken mod in %1. Stop that first.").arg(m_hunt.profile == "Default" ? tr("Modded") : m_hunt.profile), true);
        return;
    }
    ModHunt h = ModHunt::start(g->id, *pack);
    if (!h.running()) {
        setStatus(tr("Turn on at least two mods: with one, it can only be that one."), true);
        return;
    }
    m_hunt = h;
    saveHunt();
    QString error;
    if (!applyHunt(m_hunt.onNow(), &error)) {
        setStatus(error, true);
        return;
    }
    m_gameExit.clear();
    emit gameExitChanged();
    emit huntChanged();
    setStatus(tr("Test %1: %Ln mods on. Play, then say how it went.", nullptr, int(m_hunt.onNow().size())).arg(1));
}

void Backend::huntAnswer(bool stillBroken) {
    if (!m_hunt.running() || !m_hunt.found().isEmpty())
        return;
    m_hunt.answer(stillBroken);
    saveHunt();
    m_gameExit.clear();
    emit gameExitChanged();
    if (!m_hunt.found().isEmpty()) {
        emit huntChanged();
        setStatus(tr("Found it: %1").arg(hunt().value("found").toString()));
        return;
    }
    QString error;
    if (!applyHunt(m_hunt.onNow(), &error))
        setStatus(error, true);
    else
        setStatus(tr("Test %1: %Ln mods on. Play, then say how it went.", nullptr, int(m_hunt.onNow().size())).arg(m_hunt.step + 1));
    emit huntChanged();
}

void Backend::finishHunt(bool turnOffFound) {
    if (!m_hunt.running())
        return;
    QStringList on = m_hunt.original;
    const QString found = m_hunt.found();
    if (turnOffFound && !found.isEmpty()) {
        if (const ProfileEntry *pack = m_currentState.findProfile(m_hunt.profile)) {
            for (const QString &id : huntDependents(*pack, found, m_hunt.original))
                on.removeAll(id); // It, and what can't run without it
        }
    }
    const QString foundName = hunt().value("found").toString();
    QString error;
    const bool ok = applyHunt(on, &error);
    QFile::remove(huntPath(m_hunt.gameId));
    m_hunt = ModHunt();
    emit huntChanged();
    if (!ok)
        setStatus(error, true);
    else if (turnOffFound && !found.isEmpty())
        setStatus(tr("Turned off %1. Everything else is back as it was.").arg(foundName));
    else
        setStatus(tr("Your mods are back as they were."));
}

QVariantMap Backend::gameExit() const {
    const GameEntry *g = selectedGame();
    if (!g || m_gameExit.value("gameId").toString() != g->id)
        return {};
    return m_gameExit;
}

bool Backend::gameRunning() const {
    const GameEntry *g = selectedGame();
    return g && m_watch.running() && m_watch.gameId() == g->id;
}

void Backend::dismissGameExit() {
    m_gameExit.clear();
    emit gameExitChanged();
}
