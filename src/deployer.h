#pragma once

#include <QCoreApplication>
#include <QFileInfo>
#include <QList>
#include <QString>
#include <QStringList>

#include "models.h"

struct GameModState {
    QString gameId;
    QString activeProfile = QStringLiteral("Default");
    QString lastModdedProfile; // What Play with Mods goes back to from Vanilla
    QString deployedProfile;
    QString deployedFingerprint;
    bool setupCompleted = false;
    bool launchOptionSet = false; // The user put the overrides into their launcher, because Modbox can't find the prefix
    QString thunderstoreSlugOverride;
    QString nexusDomainOverride;
    QString loaderTypeOverride;
    QString customLaunchCommand;
    QList<ProfileEntry> profiles;

    ProfileEntry *findProfile(const QString &name);
    const ProfileEntry *findProfile(const QString &name) const;
    static QString profileFingerprint(const ProfileEntry &profile);
    bool needsDeploy() const;
    QJsonObject toJson() const;
    static GameModState fromJson(const QJsonObject &obj);
};

struct DeployResult {
    bool ok = false;
    int filesDeployed = 0;
    int backupsCreated = 0;
    int conflictsResolved = 0;
    QString message;
};

class Deployer {
    Q_DECLARE_TR_FUNCTIONS(Deployer)

public:
    explicit Deployer(const QString &dataRoot = {});

    QString dataRoot() const { return m_dataRoot; }
    QString stagingRoot(const QString &gameId) const;
    QString backupRoot(const QString &gameId) const;
    QString deploymentRecordPath(const QString &gameId) const;
    QString stateFilePath(const QString &gameId) const;

    // Load/save per-game profile & mod state (always guarantees Vanilla + Default exist).
    GameModState loadState(const QString &gameId) const;
    bool saveState(const GameModState &state, QString *error = nullptr) const;

    // Profile operations. A name has at most 40 characters, is taken in any letter case, and can't
    // be one that Vanilla and Default have or are shown under.
    bool createProfile(const QString &gameId, const QString &name, const QString &cloneFrom = {}, QString *error = nullptr) const;
    bool deleteProfile(const QString &gameId, const QString &name, QString *error = nullptr) const;
    bool renameProfile(const QString &gameId, const QString &from, const QString &to, QString *error = nullptr) const;
    bool setActiveProfile(const QString &gameId, const QString &name, QString *error = nullptr) const;

    // Whether a new or renamed pack can have this name.
    static bool isFreeName(const GameModState &state, const QString &name, QString *error = nullptr);

    // Mod installation from local archive, single file (.pak/.dll/.asi), or directory.
    bool installFromPath(const GameEntry &game,
                         const QString &profileName,
                         const QString &localPath,
                         const ModEntry &metadataHint,
                         ModEntry *installedOut = nullptr,
                         QString *error = nullptr) const;

    // Mod toggles, removal, priority ordering, and conflict analysis.
    bool setModEnabled(const QString &gameId, const QString &profileName, const QString &modId, bool enabled, QString *error = nullptr) const;
    bool moveModPriority(const QString &gameId, const QString &profileName, const QString &modId, int delta, QString *error = nullptr) const;
    bool removeMod(const QString &gameId, const QString &profileName, const QString &modId, QString *error = nullptr) const;

    static void recomputeConflicts(ProfileEntry *profile);

    // Non-destructive symlink deployment & clean vanilla rollback.
    DeployResult deployProfile(const GameEntry &game, const QString &profileName, bool autoPatchProton = false) const;
    DeployResult undeploy(const GameEntry &game, bool unpatchProton = false) const;

    // The folder a game's mods are in right now, or "" when none are or the record is from before it
    // kept the path. Mods can make a folder look like another game's root, so this one goes first.
    QString deployedFolder(const QString &gameId) const;

    // The game whose mods are in this folder right now, under whatever path it is reached, or "".
    QString deployedGameAt(const QString &folder) const;

    // Helpers exposed for testing & reuse by StoreClient / PackSync.
    static QString sha256File(const QString &path);
    static QString resolveCaseInsensitivePath(const QString &rootDir, const QString &relativePath);
    // Removes the folders a file was in, up to but not including root, as long as they are empty.
    static void removeEmptyParents(const QString &filePath, const QString &root);

    static QString findUnrealPaksDir(const QString &installPath);
    static QString findUnrealWin64Dir(const QString &installPath);
    static bool extractArchive(const QString &archivePath, const QString &destDir, QString *error = nullptr);
    static QString sanitizeModId(const QString &raw);

    // Settings that came with a pack are one entry in the mod list, staged under the paths they
    // have in the game folder. No Thunderstore package can have an id that starts like this.
    static QString packSettingsPrefix() { return QStringLiteral("modbox.settings."); }

private:
    QString m_dataRoot;

    static bool isBuiltIn(const QString &profileName);

    // True for a link Modbox put into a game folder, false for files and the user's own links.
    bool isOurLink(const QFileInfo &file) const;

    // undeploy() for callers that hold the game's lock.
    DeployResult restoreGame(const GameEntry &game, bool unpatchProton) const;

    // Deletes staged mod folders that no profile and no deployed game uses any more.
    void releaseStaging(const QString &gameId, const QStringList &folders) const;

    // Maps staged files inside stagingDir into normalized relative target paths inside game.installPath.
    static QHash<QString, QString> computeFileMapping(const GameEntry &game,
                                                      const QString &modId,
                                                      const QString &stagingDir,
                                                      QString *detectedKindOut);
};
