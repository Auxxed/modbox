#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>
#include <memory>

#include "deployer.h"
#include "fomod.h"
#include "gamediscovery.h"
#include "gamewatch.h"
#include "modhunt.h"
#include "models.h"
#include "nexuscollection.h"
#include "packsync.h"
#include "savegames.h"
#include "stardew.h"
#include "storeclient.h"

class QNetworkReply;
class QTemporaryDir;

class Backend : public QObject {
    Q_OBJECT

    Q_PROPERTY(QVariantList games READ games NOTIFY gamesChanged)
    Q_PROPERTY(QVariantList moddableGames READ moddableGames NOTIFY gamesChanged)
    Q_PROPERTY(QVariantList otherGames READ otherGames NOTIFY gamesChanged)
    Q_PROPERTY(QString selectedGameId READ selectedGameId NOTIFY selectionChanged)
    Q_PROPERTY(int selectedGameIndex READ selectedGameIndex WRITE setSelectedGameIndex NOTIFY selectionChanged)
    Q_PROPERTY(QVariantMap currentGame READ currentGame NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList profiles READ profiles NOTIFY profileStateChanged)
    Q_PROPERTY(QString activeProfile READ activeProfile NOTIFY profileStateChanged)
    Q_PROPERTY(QString deployedProfile READ deployedProfile NOTIFY profileStateChanged)
    Q_PROPERTY(QString moddedProfile READ moddedProfile NOTIFY profileStateChanged)
    Q_PROPERTY(bool needsDeploy READ needsDeploy NOTIFY profileStateChanged)
    Q_PROPERTY(bool modSetupReady READ modSetupReady NOTIFY profileStateChanged)
    Q_PROPERTY(QString setupStep READ setupStep NOTIFY profileStateChanged)
    Q_PROPERTY(QString unsupportedReason READ unsupportedReason NOTIFY profileStateChanged)
    Q_PROPERTY(QString unsupportedCommand READ unsupportedCommand NOTIFY profileStateChanged)
    Q_PROPERTY(QVariantMap pendingLink READ pendingLink NOTIFY pendingLinkChanged)
    Q_PROPERTY(bool fomodActive READ fomodActive NOTIFY fomodChanged)
    Q_PROPERTY(QVariantMap fomodState READ fomodState NOTIFY fomodChanged)
    Q_PROPERTY(QString modSetupSummary READ modSetupSummary NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList mods READ mods NOTIFY profileStateChanged)
    Q_PROPERTY(int outdatedModCount READ outdatedModCount NOTIFY profileStateChanged)
    Q_PROPERTY(QVariantMap scriptExtender READ scriptExtender NOTIFY profileStateChanged)
    Q_PROPERTY(bool canCheckUpdates READ canCheckUpdates NOTIFY profileStateChanged)
    Q_PROPERTY(QVariantMap protonReport READ protonReport NOTIFY profileStateChanged)
    Q_PROPERTY(QStringList manualOverrides READ manualOverrides NOTIFY profileStateChanged)
    Q_PROPERTY(QVariantList loaderLogs READ loaderLogs NOTIFY profileStateChanged)
    // Copies of the selected game's saves, newest first, and where it keeps them.
    Q_PROPERTY(QVariantList saveBackups READ saveBackups NOTIFY savesChanged)
    Q_PROPERTY(QVariantList saveFolders READ saveFolders NOTIFY savesChanged)
    // The look for the mod that breaks the selected game, or empty.
    Q_PROPERTY(QVariantMap hunt READ hunt NOTIFY huntChanged)
    // How the selected game last closed after Modbox started it, or empty; and whether it runs now.
    Q_PROPERTY(QVariantMap gameExit READ gameExit NOTIFY gameExitChanged)
    Q_PROPERTY(bool gameRunning READ gameRunning NOTIFY gameExitChanged)

    Q_PROPERTY(QVariantList storePackages READ storePackages NOTIFY storeChanged)
    Q_PROPERTY(int storeMore READ storeMore NOTIFY storeChanged) // Matches not in the list yet
    Q_PROPERTY(QString linkedCommunity READ linkedCommunity NOTIFY linkedCommunityChanged)
    Q_PROPERTY(QString storeSource READ storeSource WRITE setStoreSource NOTIFY storeChanged)
    Q_PROPERTY(QString storeQuery READ storeQuery WRITE setStoreQuery NOTIFY storeChanged)
    Q_PROPERTY(QString storeSort READ storeSort WRITE setStoreSort NOTIFY storeChanged)
    Q_PROPERTY(bool storeLoading READ storeLoading NOTIFY storeChanged)
    Q_PROPERTY(bool storeUnavailable READ storeUnavailable NOTIFY storeChanged)
    Q_PROPERTY(QString storeUnavailableReason READ storeUnavailableReason NOTIFY storeChanged)
    Q_PROPERTY(QString storeStatus READ storeStatus NOTIFY storeChanged)
    Q_PROPERTY(bool nexusFilesLoading READ nexusFilesLoading NOTIFY nexusFilesChanged)
    Q_PROPERTY(QVariantList nexusModFiles READ nexusModFiles NOTIFY nexusFilesChanged)
    Q_PROPERTY(QString nexusFilesError READ nexusFilesError NOTIFY nexusFilesChanged)
    Q_PROPERTY(QVariantMap nexusCollection READ nexusCollection NOTIFY nexusCollectionChanged)
    Q_PROPERTY(bool nexusCollectionLoading READ nexusCollectionLoading NOTIFY nexusCollectionChanged)
    // The active pack's collection while files of it are missing: name, size, left, next, elsewhere, running.
    Q_PROPERTY(QVariantMap collection READ collection NOTIFY profileStateChanged)
    Q_PROPERTY(QString nexusCollectionError READ nexusCollectionError NOTIFY nexusCollectionChanged)

    Q_PROPERTY(QStringList configFiles READ configFiles NOTIFY configChanged)
    Q_PROPERTY(QStringList configFileLabels READ configFileLabels NOTIFY configChanged)
    Q_PROPERTY(int selectedConfigIndex READ selectedConfigIndex WRITE setSelectedConfigIndex NOTIFY configChanged)
    Q_PROPERTY(QVariantList configFields READ configFields NOTIFY configChanged)

    Q_PROPERTY(bool lanSharing READ lanSharing NOTIFY syncChanged)
    Q_PROPERTY(QString lanShareUrl READ lanShareUrl NOTIFY syncChanged)
    Q_PROPERTY(QString lanFirewallCommand READ lanFirewallCommand NOTIFY syncChanged)
    Q_PROPERTY(QString lastExportCode READ lastExportCode NOTIFY syncChanged)
    Q_PROPERTY(QString lastBundlePath READ lastBundlePath NOTIFY syncChanged)

    Q_PROPERTY(bool autoPatchProton READ autoPatchProton WRITE setAutoPatchProton NOTIFY settingsChanged)
    Q_PROPERTY(QString newVersion READ newVersion NOTIFY settingsChanged)
    Q_PROPERTY(bool lookForNewVersion READ lookForNewVersion WRITE setLookForNewVersion NOTIFY settingsChanged)
    Q_PROPERTY(QString nexusApiKey READ nexusApiKey WRITE setNexusApiKey NOTIFY settingsChanged)
    Q_PROPERTY(QString gameFilter READ gameFilter WRITE setGameFilter NOTIFY gamesChanged)

    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(bool statusError READ statusError NOTIFY statusChanged)

public:
    explicit Backend(const DiscoveryPaths &paths = DiscoveryPaths::defaults(),
                     const QString &dataRoot = {},
                     bool autoDiscover = true,
                     QObject *parent = nullptr);

    QVariantList games() const;
    QVariantList moddableGames() const;
    QVariantList otherGames() const;
    QString selectedGameId() const;
    int selectedGameIndex() const { return m_selectedGameIndex; }
    void setSelectedGameIndex(int index);
    QVariantMap currentGame() const;
    QVariantList profiles() const;
    QString activeProfile() const;
    QString deployedProfile() const;
    // While playing without mods: the profile Play with Mods returns to, or "" when none has mods on.
    QString moddedProfile() const;
    bool needsDeploy() const;
    bool modSetupReady() const { return setupStep() == "ready" || setupStep() == "blocked"; }
    // What stands between this game and working mods:
    //   ready, blocked (online game), unsupported (see unsupportedReason), setup (1-click setup),
    //   firstStart (Proton's folder for it appears when the game is started once),
    //   launchOption (Modbox can't find that folder, so the launcher needs the launch option).
    QString setupStep() const;
    QString unsupportedReason() const;
    QString unsupportedCommand() const; // What to run in a terminal to change that, or empty
    // A mod from a nexusmods.com link that waits for the user's yes: {gameTitle, modName}, or empty.
    QVariantMap pendingLink() const;
    bool fomodActive() const { return m_fomod != nullptr; }
    QVariantMap fomodState() const;
    QString modSetupSummary() const;
    QVariantList mods() const;
    int outdatedModCount() const;
    bool canCheckUpdates() const;
    QVariantMap protonReport() const;
    QStringList manualOverrides() const; // Added by hand to this pack
    QVariantList loaderLogs() const;
    Q_INVOKABLE QVariantList discoverLoaderLogs() const { return loaderLogs(); }
    QVariantList saveBackups() const;
    QVariantList saveFolders() const;
    QVariantMap hunt() const;
    QVariantMap gameExit() const;
    bool gameRunning() const;

    // Saves
    Q_INVOKABLE void backUpSaves();
    Q_INVOKABLE void restoreSaves(const QString &backupId);
    Q_INVOKABLE void openSaveFolder();

    // Finding the mod that breaks the game: the player tries it with half of them, and says how it went.
    Q_INVOKABLE void startHunt();
    Q_INVOKABLE void huntAnswer(bool stillBroken);
    Q_INVOKABLE void finishHunt(bool turnOffFound); // Everything back as it was, but for the mod found if asked
    Q_INVOKABLE void dismissGameExit();
    Q_INVOKABLE QVariantMap readLoaderLog(int index = 0) const;
    Q_INVOKABLE void copyLoaderLog(const QString &text);
    Q_INVOKABLE void copyModList();

    QVariantList storePackages() const;
    int storeMore() const;
    Q_INVOKABLE void showMoreStore();
    // The Thunderstore community linked to this game by hand, or "" when Modbox matched it.
    QString linkedCommunity() const;
    QString storeSource() const { return m_storeSource; }
    void setStoreSource(const QString &source);
    QString storeQuery() const { return m_storeQuery; }
    void setStoreQuery(const QString &query);
    QString storeSort() const { return m_storeSort; }
    void setStoreSort(const QString &sort);
    bool storeLoading() const { return m_storeLoading; }
    bool storeUnavailable() const { return m_storeUnavailable; }
    QString storeUnavailableReason() const { return m_storeUnavailableReason; }
    QString storeStatus() const { return m_storeStatus; }
    bool nexusFilesLoading() const { return m_nexusFilesLoading; }
    QVariantList nexusModFiles() const { return m_nexusModFiles; }
    QString nexusFilesError() const { return m_nexusFilesError; }
    QVariantMap nexusCollection() const;
    bool nexusCollectionLoading() const { return m_nexusCollectionLoading; }
    QString nexusCollectionError() const { return m_nexusCollectionError; }

    QStringList configFiles() const;
    QStringList configFileLabels() const;
    int selectedConfigIndex() const { return m_selectedConfigIndex; }
    void setSelectedConfigIndex(int index);
    QVariantList configFields() const;

    bool lanSharing() const { return m_packSync.isLanSharing(); }
    QString lanShareUrl() const { return m_packSync.lanShareUrl(); }
    // What lets friends through while sharing with Omarchy's firewall on, or "" when nothing blocks them.
    QString lanFirewallCommand() const;
    QString lastExportCode() const { return m_lastExportCode; }
    QString lastBundlePath() const { return m_lastBundlePath; }
    // Where profile codes and the mods in shared packs come from. Tests point it at their own server.
    void setThunderstoreUrl(const QString &url) { m_thunderstoreUrl = url; }
    void setGithubUrls(const QString &api, const QString &web) { // for tests
        m_githubApi = api;
        m_githubWeb = web;
    }
    void setSmapiUrl(const QString &url) { m_smapiApi = url; } // for tests
    void setNexusUrl(const QString &url) {
        m_nexusUrl = url;
        m_store.setNexusUrl(url);
    }
    void setLootBaseUrl(const QString &url) { m_lootBaseUrl = url; }

    bool autoPatchProton() const { return m_autoPatchProton; }
    void setAutoPatchProton(bool enabled);
    // The newest Modbox, such as "0.5.0", or "" if this is it
    QString newVersion() const;
    bool lookForNewVersion() const { return m_lookForNewVersion; }
    void setLookForNewVersion(bool enabled);
    void setReleaseUrl(const QString &url) { m_releaseUrl = url; }
    // Asks GitHub, at most once a day.
    void checkForNewVersion();
    Q_INVOKABLE void openNewVersionPage();
    QString nexusApiKey() const { return m_nexusApiKey; }
    void setNexusApiKey(const QString &key);
    QString gameFilter() const { return m_gameFilter; }
    void setGameFilter(const QString &filter);

    bool busy() const { return m_busy || m_working; }
    QString statusMessage() const { return m_statusMessage; }
    bool statusError() const { return m_statusError; }

    // Game & profile management
    // Every game found, with what its packs and the user's settings say about it.
    static QList<GameEntry> gamesWithState(const DiscoveryPaths &paths, const Deployer &deployer);
    // Adds a game by hand, or changes one, unless its folder or name already belongs to another.
    static bool saveCustomGame(const DiscoveryPaths &paths, const Deployer &deployer, GameEntry *game, QString *error);
    // Starts a game with or without its mods. NeedsSteam: Steam isn't running, and has to be.
    enum class Started { No, Yes, NeedsSteam };
    static Started startGame(const GameEntry &game, const QString &profile, const Deployer &deployer);
    static bool isNewerVersion(const QString &have, const QString &latest);
    static QString nexusDisplayName(const QString &modName, const QString &fileName);
    static QString loaderTypeIn(const GameModState &state, const QString &current);
    Q_INVOKABLE void rescanGames();
    Q_INVOKABLE void selectGameById(const QString &gameId);
    Q_INVOKABLE void selectAdjacentGame(int delta);
    Q_INVOKABLE void launchOriginalGame();
    Q_INVOKABLE void launchWithMods();
    Q_INVOKABLE bool addCustomGame(const QString &title,
                                   const QString &installPath,
                                   const QString &loaderType,
                                   const QString &thunderstoreSlug,
                                   const QString &nexusDomain,
                                   const QString &launchCommand);
    Q_INVOKABLE bool removeCustomGame(const QString &gameId);
    Q_INVOKABLE void confirmLaunchOption();
    Q_INVOKABLE void updateGameSettings(const QString &thunderstoreSlug,
                                        const QString &nexusDomain,
                                        const QString &loaderType,
                                        const QString &launchCommand);
    Q_INVOKABLE void selectProfile(const QString &name);
    Q_INVOKABLE bool createProfile(const QString &name, bool cloneCurrent);
    Q_INVOKABLE bool renameProfile(const QString &from, const QString &to);
    Q_INVOKABLE void deleteProfile(const QString &name);

    // Mod actions
    Q_INVOKABLE void toggleMod(const QString &modId);
    Q_INVOKABLE void enableMods(const QStringList &modIds);
    Q_INVOKABLE void moveMod(const QString &modId, int delta);
    Q_INVOKABLE void sortLoadOrder();
    Q_INVOKABLE void removeMod(const QString &modId);
    Q_INVOKABLE QVariantMap inspectModConflicts(const QString &modId) const;
    Q_INVOKABLE bool resolveConflictWinner(const QString &winnerModId, const QString &loserModId);
    Q_INVOKABLE bool installLocalMod(const QString &localPathOrUrl);
    Q_INVOKABLE void setFomodOption(int groupIndex, int pluginIndex, bool selected);
    Q_INVOKABLE void fomodNext();
    Q_INVOKABLE void fomodBack();
    Q_INVOKABLE void confirmFomodInstall();
    Q_INVOKABLE void cancelFomodInstall();
    Q_INVOKABLE void deployActiveProfile();
    Q_INVOKABLE void undeployCurrentGame();
    Q_INVOKABLE void launchCurrentGame();

    // Storefront actions
    Q_INVOKABLE void refreshStore(bool forceRefresh = false);
    Q_INVOKABLE void installStorePackage(const QString &fullName);
    // Downloads a mod from the Nexus list, or opens its page where Nexus wants a click there.
    Q_INVOKABLE void installNexusMod(const QString &packageUrl, const QString &fullName, const QString &name);
    Q_INVOKABLE void fetchNexusModFiles(const QString &packageUrl);
    Q_INVOKABLE void clearNexusModFiles();
    Q_INVOKABLE void installNexusModFile(const QString &packageUrl, const QString &modName, const QString &fileId, const QString &fileName = {});
    Q_INVOKABLE void fetchNexusCollection(const QString &urlOrSlug);
    Q_INVOKABLE void clearNexusCollection();
    Q_INVOKABLE void installNexusCollection(bool includeOptional = false);
    QVariantMap collection() const;
    Q_INVOKABLE void continueCollection();
    Q_INVOKABLE void pauseCollection();
    Q_INVOKABLE void skipCollectionFile();
    Q_INVOKABLE void forgetCollection(); // Leaves what is here and what isn't as it is
    Q_INVOKABLE void openModWebPage(const QString &url);
    Q_INVOKABLE void checkModUpdates();
    QVariantMap scriptExtender() const;
    Q_INVOKABLE void addScriptExtender();
    Q_INVOKABLE void updateMod(const QString &modId);
    Q_INVOKABLE void updateAllMods();
    Q_INVOKABLE void runOneClickSetup();
    Q_INVOKABLE void loadThunderstoreCommunities();
    Q_INVOKABLE void unlinkThunderstore();

    // Desktop shortcuts & drag-and-drop
    Q_INVOKABLE void openGameFolder();
    Q_INVOKABLE void openNexusPage();
    Q_INVOKABLE void openNexusApiKeysPage();
    Q_INVOKABLE void openSteamWorkshop();
    Q_INVOKABLE void handleDroppedUrls(const QList<QUrl> &urls);
    Q_INVOKABLE void handleNxmLink(const QString &nxmUrl);
    Q_INVOKABLE void acceptLink();
    Q_INVOKABLE void dismissLink();

    // Proton & config actions
    Q_INVOKABLE void patchProtonPrefix();
    Q_INVOKABLE void unpatchProtonPrefix();
    Q_INVOKABLE void addManualDllOverride(const QString &dllOverride);
    Q_INVOKABLE void removeManualDllOverride(const QString &dllOverride);
    Q_INVOKABLE void updateConfigValue(const QString &section, const QString &key, const QString &value);
    Q_INVOKABLE void copyText(const QString &text, const QString &label = {});

    // Pack sync, r2modman codes & LAN share
    Q_INVOKABLE void exportUniversalPack();
    Q_INVOKABLE void openPacksFolder();
    Q_INVOKABLE void importUniversalPack(const QString &bundlePathOrUrl, const QString &targetProfileName = {});
    Q_INVOKABLE void exportR2ModmanCode();
    Q_INVOKABLE void importR2ModmanCode(const QString &codeOrPayload, const QString &targetProfileName = {});
    Q_INVOKABLE void toggleLanShare();
    Q_INVOKABLE void clearStatus();

signals:
    void gamesChanged();
    void selectionChanged();
    void profileStateChanged();
    void storeChanged();
    void nexusFilesChanged();
    void nexusFileChoiceNeeded(const QVariantMap &mod);
    void nexusCollectionChanged();
    void collectionOffered(const QString &url);
    void linkedCommunityChanged();
    void configChanged();
    void syncChanged();
    void settingsChanged();
    void statusChanged();
    void pendingLinkChanged();
    void fomodChanged();
    void savesChanged();
    void huntChanged();
    void gameExitChanged();

private:
    static void applyState(GameEntry *game, const Deployer &deployer);
    const GameEntry *selectedGame() const;
    const GameEntry *gameById(const QString &gameId) const;
    void selectRow(const QString &gameId);
    void refreshGame(const QString &gameId);
    bool isShown(const QString &source, const QString &community) const;
    QList<GameEntry> filteredGames() const;
    void reloadCurrentGameState();
    void clearStore();
    void reloadConfigs();
    void setStatus(const QString &message, bool isError = false);
    void setBusy(bool busy);
    // Runs a long job on a thread of its own and waits for it. Meanwhile the window draws and shows
    // that it is busy, but takes no clicks, and what arrives from the internet waits in m_later.
    void work(const QString &label, const std::function<void()> &job);
    // A slot that never runs in the middle of work().
    template <typename F>
    auto whenFree(F slot) {
        return [this, slot](const auto &...args) {
            if (m_working)
                m_later.append([slot, args...] { slot(args...); });
            else
                slot(args...);
        };
    }
    void catchUp();
    bool m_working = false;
    QList<std::function<void()>> m_later;
    void loadSettings();
    void saveSettings() const;
    void processDownloadQueue();

    DiscoveryPaths m_paths;
    Deployer m_deployer;
    SaveGames m_saves;
    ModHunt m_hunt; // Of the selected game
    GameWatch m_watch;
    QVariantMap m_gameExit;
    QString huntPath(const QString &gameId) const;
    // True when it changed the pack: every mod under suspicion was removed, so the rest is back on.
    bool loadHunt(const QString &gameId);
    bool refusedForHunt();
    void saveHunt();
    // Turns on what the hunt tries now, and only that, and puts it into the game.
    bool applyHunt(const QStringList &on, QString *error);
    QString backUpBeforePlay(const GameEntry &game, const QString &pack);
    StoreClient m_store;
    PackSync m_packSync;
    QNetworkAccessManager m_nam;

    QList<GameEntry> m_allGames;
    QString m_gameFilter;
    int m_selectedGameIndex = -1;

    GameModState m_currentState;
    ProtonReport m_protonReport;

    QList<StorePackage> m_rawCatalog;
    QList<ThunderstoreCommunity> m_communities;
    bool m_rematchGames = false;   // No community list yet at startup: match again once it arrives
    QString m_storeGameId;         // The game the store fields below belong to
    QString m_storeSource = QStringLiteral("thunderstore");
    QString m_storeQuery;
    QString m_storeSort = QStringLiteral("downloads");
    int m_storeLimit = 80; // How many of the matches the list shows
    bool m_storeLoading = false;
    bool m_storeUnavailable = false;
    QString m_storeUnavailableReason;
    QString m_storeStatus;

    QStringList m_configFiles;
    int m_selectedConfigIndex = 0;
    QList<ConfigField> m_configFields;

    QString m_lastExportCode;
    QString m_lastBundlePath;
    QString m_thunderstoreUrl = PackSync::defaultThunderstoreUrl();
    QString m_lootBaseUrl;
    void finishSortLoadOrder(const GameEntry &game, const QString &profileName, const QByteArray &masterlistYaml);

    bool m_autoPatchProton = true;
    QString m_nexusApiKey;
    QString m_settingsPath;

    bool m_busy = false;
    QString m_statusMessage;
    bool m_statusError = false;

    // One 1-click setup at a time, tied to the game it was started for: the user may look at
    // another game while the loader downloads.
    struct SetupRun {
        QString gameId;
        QString profile;
        QString catalogSlug;   // Set while waiting for that Thunderstore community's catalog
        QStringList installed;
    };
    SetupRun m_setup;
    void adoptLoaderType(const QList<StorePackage> &packages);
    void installSetupPackages(QList<StorePackage> packages);
    // The newest release of each tool, in the same order; an empty fullName where GitHub had none.
    void fetchGithubReleases(const QList<GithubTool> &tools, std::function<void(const QList<StorePackage> &)> done);
    StorePackage githubUpdate(const ModEntry &mod) const;
    SmapiUpdate smapiUpdate(const ModEntry &mod) const;
    void updateFromSmapiAnswer(const GameEntry &game, const ModEntry &mod);
    void failSetup(const QString &message);
    void finishSetup();
    static bool profileHasLoader(const ProfileEntry &profile, const QString &loaderType);
    bool loaderReady(const GameEntry &game) const;
    // Why this game's mods can't work with Modbox, or "" when they can.
    QString unsupportedReason(const GameEntry &game) const;
    static bool needsProton(const GameEntry &game);
    void findPrefix(const QString &gameId);
    // Puts a mod into a pack, and the pack into the game if it is the one in use. Sets the status.
    bool addMod(const GameEntry &game, const QString &profile, const QString &path, const ModEntry &hint, bool remove, QString *error = nullptr);
    bool startFomodWizard(const GameEntry &game, const QString &profile, const QString &path, const ModEntry &hint, bool remove, QString *error = nullptr);
    QString addedMessage(const GameEntry &game, const QString &profile, const QString &name) const;
    bool inUse(const QString &gameId, const QString &profile) const;
    QString installedFolder(const QString &gameId, const QString &profile, const QString &modId) const;
    void noticeOutsideChanges();
    // Like the Deployer's, and what it has to tell the user goes into the next status.
    // While the game runs it waits until the game is closed.
    DeployResult deploy(const GameEntry &game, const QString &profile, bool autoPatchProton = false);
    void deployWaiting();
    QHash<QString, qint64> m_waitingGames; // Game id -> when it was last seen running
    QTimer m_waitingTimer;
    bool refusedForRunning(const GameEntry &game);
    DeployResult undeploy(const GameEntry &game, bool unpatchProton = false);
    QString m_notice;
    bool refusedForAntiCheat(const GameEntry &game);

    struct FomodSession {
        GameEntry game;
        QString profile;
        ModEntry hint;
        QString sourcePath;
        bool removeSource = false;
        std::unique_ptr<QTemporaryDir> tempDir;
        FomodConfig config;
        QList<QList<QSet<int>>> selections;
        int visibleStepCursor = 0;
    };
    std::unique_ptr<FomodSession> m_fomod;

    // One shared pack at a time goes into its new profile, whatever game is on screen meanwhile.
    struct PackRun {
        GameEntry game;
        PackContents pack;
        PackInstall install;
        QString previousProfile;
        QSet<int> retried;
        int waiting = 0; // Downloads still to come
    };
    std::unique_ptr<PackRun> m_pack;
    QString savePackFile();
    void importPackFile(const QString &gameId, const QString &path, const QString &profileName);
    void packDownloadDone(int index, const QString &archivePath);
    void finishPackImport();

    struct QueuedDownload {
        GameEntry game;
        QString profileName;
        StorePackage pkg;
        bool isSetup = false;
        int packIndex = -1; // Into m_pack's downloads
    };
    QList<QueuedDownload> m_downloadQueue;
    bool m_downloading = false;
    QStringList m_failedDownloads; // Names, until the queue is empty
    bool m_updatesLeft = false;    // "Update all" couldn't do every one

    struct NexusLink {
        QString url, domain, modId, fileId, query, gameId, modName;
    };
    NexusLink m_link;         // Waits for the user's yes
    QString m_linkWithoutKey; // Clicked before there was an API key
    QString m_nexusUrl = QStringLiteral("https://api.nexusmods.com");
    QString m_githubApi = QStringLiteral("https://api.github.com");
    QString m_githubWeb = QStringLiteral("https://github.com");
    QString m_smapiApi = QStringLiteral("https://smapi.io/api");
    QString m_releaseUrl = QStringLiteral("https://api.github.com/repos/Auxxed/modbox/releases/latest");
    bool m_lookForNewVersion = true;
    QString m_newestVersion;
    qint64 m_newestVersionChecked = 0; // Seconds since 1970
    // Names of the mods in this pack that are on and say they need this one.
    static QStringList neededBy(const ProfileEntry &pack, const QString &modId);
    // (id, name) of mods in this pack that are off even though this enabled mod says it needs them.
    static QList<QPair<QString, QString>> disabledDependencies(const ProfileEntry &pack, const ModEntry &mod);
    QNetworkReply *askNexus(const QString &path, const QString &query = {});
    void downloadFromNexus(NexusLink link, const QString &profile);
    QTimer m_nexusSearchTimer;
    QPointer<QNetworkReply> m_nexusFilesReply;
    bool m_nexusFilesLoading = false;
    QVariantList m_nexusModFiles;
    QString m_nexusFilesError;
    QPointer<QNetworkReply> m_nexusCollectionReply;
    bool m_nexusCollectionLoading = false;
    QString m_nexusCollectionError;
    NexusCollectionInfo m_nexusCollection;
    struct { // Empty while no collection is coming in
        QString gameId, profile;
        bool runs(const QString &game, const QString &pack) const { return !pack.isEmpty() && game == gameId && pack == profile; }
        QHash<QString, QString> keys; // From links that came while another file was on its way, by file
    } m_collecting;
    void nextFromCollection(bool asked = false);
    void stopCollecting(const QString &message, bool isError);
    void downloadNexusFile(const NexusLink &link, const QString &profile, const QString &id, const QString &version);
    QFileSystemWatcher m_stateWatcher;

    // Puts packages into the download queue, except those that are only needed and already there.
    int queueChain(const GameEntry &game, const QList<StorePackage> &chain, const QStringList &wanted);
    void setUpdateCatalog(const QString &community, const QList<StorePackage> &packages);
    void loadUpdateCatalog();
    void updateMods(const QStringList &ids);
    struct NexusFileUpdate {
        QString fileId;
        QString version;
        QString fileName;
    };
    struct NexusUpdateTarget {
        QString modIdKey;
        QString installedFileId;
        QString installedVersion;
    };
    struct NexusUpdateGroup {
        QString domain;
        QString modId;
        QList<NexusUpdateTarget> mods;
    };
    static bool nexusFileIdentity(const ModEntry &mod, QString *domainOut = nullptr, QString *modIdOut = nullptr, QString *fileIdOut = nullptr);
    static NexusFileUpdate findNexusReplacement(const QJsonObject &filesAnswer, const QString &installedFileId, const QString &installedVersion);
    NexusFileUpdate nexusUpdate(const ModEntry &mod) const;
    void checkNextNexusUpdateGroup(quint64 generation);
    void finishOneUpdateCheck(const QString &error = {});
    StorePackage update(const ModEntry &mod, const UnityBuild &build) const; // The newer version, or an empty package
    QList<StorePackage> m_updateCatalog; // Thunderstore's newest for the selected game
    QHash<QString, qsizetype> m_updateIndex;
    QHash<QString, NexusFileUpdate> m_nexusUpdates; // mod.id.toLower() -> verified file_updates replacement
    QHash<QString, StorePackage> m_githubUpdates;   // tool id, lower case -> newest release
    QString m_githubUpdatesGame;
    QHash<QString, SmapiUpdate> m_smapiUpdates; // UniqueID, lower case -> what smapi.io says is newer
    QString m_smapiUpdatesGame;
    QList<NexusUpdateGroup> m_nexusUpdateQueue;
    QPointer<QNetworkReply> m_nexusUpdateReply;
    quint64 m_nexusUpdateGen = 0;
    QString m_updateCommunity;
    bool m_checkingUpdates = false;
    int m_pendingUpdateChecks = 0;
    QString m_updateCheckGame;
    QStringList m_updateCheckErrors;
};
