#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "deployer.h"
#include "gamediscovery.h"
#include "models.h"
#include "packsync.h"
#include "storeclient.h"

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
    Q_PROPERTY(bool needsDeploy READ needsDeploy NOTIFY profileStateChanged)
    Q_PROPERTY(bool modSetupReady READ modSetupReady NOTIFY profileStateChanged)
    Q_PROPERTY(QString modSetupSummary READ modSetupSummary NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList mods READ mods NOTIFY profileStateChanged)
    Q_PROPERTY(int outdatedModCount READ outdatedModCount NOTIFY profileStateChanged)
    Q_PROPERTY(QVariantMap protonReport READ protonReport NOTIFY profileStateChanged)

    Q_PROPERTY(QVariantList storePackages READ storePackages NOTIFY storeChanged)
    Q_PROPERTY(QString linkedCommunity READ linkedCommunity NOTIFY linkedCommunityChanged)
    Q_PROPERTY(QString storeSource READ storeSource WRITE setStoreSource NOTIFY storeChanged)
    Q_PROPERTY(QString storeQuery READ storeQuery WRITE setStoreQuery NOTIFY storeChanged)
    Q_PROPERTY(QString storeSort READ storeSort WRITE setStoreSort NOTIFY storeChanged)
    Q_PROPERTY(bool storeLoading READ storeLoading NOTIFY storeChanged)
    Q_PROPERTY(bool storeUnavailable READ storeUnavailable NOTIFY storeChanged)
    Q_PROPERTY(QString storeUnavailableReason READ storeUnavailableReason NOTIFY storeChanged)
    Q_PROPERTY(QString storeStatus READ storeStatus NOTIFY storeChanged)

    Q_PROPERTY(QStringList configFiles READ configFiles NOTIFY configChanged)
    Q_PROPERTY(int selectedConfigIndex READ selectedConfigIndex WRITE setSelectedConfigIndex NOTIFY configChanged)
    Q_PROPERTY(QVariantList configFields READ configFields NOTIFY configChanged)

    Q_PROPERTY(bool lanSharing READ lanSharing NOTIFY syncChanged)
    Q_PROPERTY(QString lanShareUrl READ lanShareUrl NOTIFY syncChanged)
    Q_PROPERTY(QString lastExportCode READ lastExportCode NOTIFY syncChanged)
    Q_PROPERTY(QString lastBundlePath READ lastBundlePath NOTIFY syncChanged)

    Q_PROPERTY(bool autoPatchProton READ autoPatchProton WRITE setAutoPatchProton NOTIFY settingsChanged)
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
    bool needsDeploy() const;
    bool modSetupReady() const;
    QString modSetupSummary() const;
    QVariantList mods() const;
    int outdatedModCount() const;
    QVariantMap protonReport() const;

    QVariantList storePackages() const;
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

    QStringList configFiles() const;
    int selectedConfigIndex() const { return m_selectedConfigIndex; }
    void setSelectedConfigIndex(int index);
    QVariantList configFields() const;

    bool lanSharing() const { return m_packSync.isLanSharing(); }
    QString lanShareUrl() const { return m_packSync.lanShareUrl(); }
    QString lastExportCode() const { return m_lastExportCode; }
    QString lastBundlePath() const { return m_lastBundlePath; }

    bool autoPatchProton() const { return m_autoPatchProton; }
    void setAutoPatchProton(bool enabled);
    QString nexusApiKey() const { return m_nexusApiKey; }
    void setNexusApiKey(const QString &key);
    QString gameFilter() const { return m_gameFilter; }
    void setGameFilter(const QString &filter);

    bool busy() const { return m_busy; }
    QString statusMessage() const { return m_statusMessage; }
    bool statusError() const { return m_statusError; }

    // Game & profile management
    Q_INVOKABLE void rescanGames();
    Q_INVOKABLE void selectGameById(const QString &gameId);
    Q_INVOKABLE void selectAdjacentGame(int delta);
    Q_INVOKABLE void launchOriginalGame();
    Q_INVOKABLE bool addCustomGame(const QString &title,
                                   const QString &installPath,
                                   const QString &loaderType,
                                   const QString &thunderstoreSlug,
                                   const QString &nexusDomain,
                                   const QString &launchCommand);
    Q_INVOKABLE bool removeCustomGame(const QString &gameId);
    Q_INVOKABLE void updateGameSettings(const QString &thunderstoreSlug,
                                        const QString &nexusDomain,
                                        const QString &loaderType,
                                        const QString &launchCommand);
    Q_INVOKABLE void selectProfile(const QString &name);
    Q_INVOKABLE bool createProfile(const QString &name, bool cloneCurrent);
    Q_INVOKABLE void deleteProfile(const QString &name);

    // Mod actions
    Q_INVOKABLE void toggleMod(const QString &modId);
    Q_INVOKABLE void moveMod(const QString &modId, int delta);
    Q_INVOKABLE void removeMod(const QString &modId);
    Q_INVOKABLE void installLocalMod(const QString &localPathOrUrl);
    Q_INVOKABLE void deployActiveProfile();
    Q_INVOKABLE void undeployCurrentGame();
    Q_INVOKABLE void launchCurrentGame();

    // Storefront actions
    Q_INVOKABLE void refreshStore(bool forceRefresh = false);
    Q_INVOKABLE void checkModUpdates();
    Q_INVOKABLE void updateMod(const QString &modId);
    Q_INVOKABLE void updateAllMods();
    Q_INVOKABLE void installStorePackage(const QString &fullName);
    Q_INVOKABLE void installNexusMod(const QString &packageUrl, const QString &fullName, const QString &modName);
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

    // Proton & config actions
    Q_INVOKABLE void patchProtonPrefix();
    Q_INVOKABLE void unpatchProtonPrefix();
    Q_INVOKABLE void addManualDllOverride(const QString &dllOverride);
    Q_INVOKABLE void updateConfigValue(const QString &section, const QString &key, const QString &value);
    Q_INVOKABLE void copyText(const QString &text, const QString &label = {});

    // Pack sync, r2modman codes & LAN share
    Q_INVOKABLE void exportUniversalPack();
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
    void linkedCommunityChanged();
    void configChanged();
    void syncChanged();
    void settingsChanged();
    void statusChanged();

private:
    const GameEntry *selectedGame() const;
    const GameEntry *gameById(const QString &gameId) const;
    static void applyState(GameEntry *game, const GameModState &state);
    void selectRow(const QString &gameId);
    void refreshGame(const QString &gameId);
    bool isShown(const QString &source, const QString &community) const;
    QList<GameEntry> filteredGames() const;
    void reloadCurrentGameState();
    void loadCachedUpdateCatalog(const GameEntry *game);
    QStringList enabledDependentsOf(const ProfileEntry &profile, const QString &modId) const;
    static bool isNewerVersion(const QString &installedVer, const QString &latestVer);
    void clearStore();
    void reloadConfigs();
    void setStatus(const QString &message, bool isError = false);
    void setBusy(bool busy);
    void loadSettings();
    void saveSettings() const;
    void processDownloadQueue();

    DiscoveryPaths m_paths;
    Deployer m_deployer;
    StoreClient m_store;
    PackSync m_packSync;
    QNetworkAccessManager m_nam;

    QList<GameEntry> m_allGames;
    QString m_gameFilter;
    int m_selectedGameIndex = -1;

    GameModState m_currentState;
    ProtonReport m_protonReport;

    QList<StorePackage> m_rawCatalog;
    QTimer m_nexusSearchTimer;
    QHash<QString, StorePackage> m_updateCatalog; // Latest known Thunderstore packages for the selected game
    QString m_updateCatalogSlug;
    QString m_checkingUpdatesSlug;
    QList<ThunderstoreCommunity> m_communities;
    bool m_rematchGames = false;   // No community list yet at startup: match again once it arrives
    QString m_storeGameId;         // The game the store fields below belong to
    QString m_storeSource = QStringLiteral("thunderstore");
    QString m_storeQuery;
    QString m_storeSort = QStringLiteral("downloads");
    bool m_storeLoading = false;
    bool m_storeUnavailable = false;
    QString m_storeUnavailableReason;
    QString m_storeStatus;

    QStringList m_configFiles;
    int m_selectedConfigIndex = 0;
    QList<ConfigField> m_configFields;

    QString m_lastExportCode;
    QString m_lastBundlePath;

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
    void installSetupPackages(const QList<StorePackage> &packages);
    void failSetup(const QString &message);
    void finishSetup();
    static bool profileHasLoader(const ProfileEntry &profile);

    // One r2modman / Gale profile import at a time, tied to the game it was started for.
    struct R2ImportRun {
        QString gameId;
        QString profile;
        QString catalogSlug;
        QStringList modStrings;
        QHash<QString, bool> enabledByMod;
        QString extractedDir;
        int installedCount = 0;
        int failedCount = 0;
    };
    R2ImportRun m_r2Import;
    void startR2Import(const QString &gameId, const QString &targetProfileName, const R2ProfileImport &imported, const QString &extractedDir);
    void queueR2ImportPackages(const QList<StorePackage> &catalog);
    void finishR2Import();

    struct QueuedDownload {
        GameEntry game;
        QString profileName;
        StorePackage pkg;
        bool isSetup = false;
        bool isR2Import = false;
        bool enabled = true;
    };
    QList<QueuedDownload> m_downloadQueue;
    bool m_downloading = false;
};
