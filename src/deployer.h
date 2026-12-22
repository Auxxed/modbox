#pragma once

#include <QCoreApplication>
#include <QFileInfo>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <functional>

#include "fomod.h"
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
    QString message; // What to tell the user, the notice included
    QString notice;  // Only what went differently than usual, such as an original that was kept elsewhere
};

// The program that starts a Bethesda game with the mods that need it.
struct ScriptExtender {
    QString name;       // "xNVSE"
    QString loader;     // "nvse_loader.exe"
    QString launcher;   // What Steam starts, which the loader takes the place of; "" where Steam starts the game itself
    QString page;       // Where to get it
    QString githubTool; // Modbox gets it from GitHub itself
};

class Deployer {
    Q_DECLARE_TR_FUNCTIONS(Deployer)

public:
    explicit Deployer(const QString &dataRoot = {});

    QString dataRoot() const { return m_dataRoot; }
    QString stagingRoot(const QString &gameId) const;
    QString backupRoot(const QString &gameId) const;
    QString deploymentRecordPath(const QString &gameId) const;
    // FromSoftware games: the me3 profile that lists the mods to start the game with, and the name me3 knows
    // the game by ("eldenring"), or "" for other games.
    QString me3ProfilePath(const QString &gameId) const;
    static QString me3GameName(const GameEntry &game);
    // The me3 program in the pack's enabled mods, or "".
    static QString me3Program(const ProfileEntry &pack);
    QString stateFilePath(const QString &gameId) const;
    QString stateCopyPath(const QString &gameId) const; // The same once more, for when that one is damaged
    // False when a game's packs are on the disk but can't be read, so nothing may be saved over them.
    bool canReadState(const QString &gameId, QString *error = nullptr) const;

    // Load/save per-game profile & mod state (always guarantees Vanilla + Default exist).
    GameModState loadState(const QString &gameId) const;
    bool saveState(const GameModState &state, QString *error = nullptr) const;

    // Loads a game's state, changes it and saves it, unless change() returns false, with every other
    // Modbox process and thread kept out meanwhile. loadState() followed by saveState() would throw
    // away what they save in between. change() must not call anything else here that changes state.
    bool updateState(const QString &gameId, const std::function<bool(GameModState &)> &change, QString *error = nullptr) const;

    // Profile operations. Cloned packs get their own copy of every mod. A name has at most 40
    // characters, is taken in any letter case, and can't be one that Vanilla and Default have or
    // are shown under.
    bool createProfile(const QString &gameId, const QString &name, const QString &cloneFrom = {}, QString *error = nullptr) const;
    bool deleteProfile(const QString &gameId, const QString &name, QString *error = nullptr) const;
    bool renameProfile(const QString &gameId, const QString &from, const QString &to, QString *error = nullptr) const;
    bool setActiveProfile(const QString &gameId, const QString &name, QString *error = nullptr) const;

    // Whether a new or renamed pack can have this name.
    static bool isFreeName(const GameModState &state, const QString &name, QString *error = nullptr);

    // Which rules tell the parts of a mod in this game apart, for modParts(). Empty if there are none.
    static QString partsKind(const GameEntry &game);

    // Mod installation from local archive, single file (.pak/.dll/.asi), or directory. Installing
    // over an older copy keeps the settings the user changed.
    bool installFromPath(const GameEntry &game,
                         const QString &profileName,
                         const QString &localPath,
                         const ModEntry &metadataHint,
                         ModEntry *installedOut = nullptr,
                         QString *error = nullptr) const;

    // Mod toggles, removal, priority ordering, and conflict analysis.
    bool setModEnabled(const QString &gameId, const QString &profileName, const QString &modId, bool enabled, QString *error = nullptr) const;
    bool moveModPriority(const QString &gameId, const QString &profileName, const QString &modId, int delta, QString *error = nullptr) const;
    bool setModAfter(const QString &gameId, const QString &profileName, const QString &modId, const QString &afterModId, QString *error = nullptr) const;
    bool reorderProfileMods(const QString &gameId, const QString &profileName, const QStringList &orderedModIds, QString *error = nullptr) const;
    bool removeMod(const QString &gameId, const QString &profileName, const QString &modId, QString *error = nullptr) const;

    static void recomputeConflicts(ProfileEntry *profile);

    // Non-destructive symlink deployment & clean vanilla rollback.
    DeployResult deployProfile(const GameEntry &game, const QString &profileName, bool autoPatchProton = false) const;
    DeployResult undeploy(const GameEntry &game, bool unpatchProton = false) const;
    // A running game has its files open, and Proton writes its own settings over Modbox's when it
    // quits, so neither of the two above touches one.
    static bool isRunning(const GameEntry &game, QString *message);

    // The folder a game's mods are in right now, or "" when none are or the record is from before it
    // kept the path. Mods can make a folder look like another game's root, so this one goes first.
    QString deployedFolder(const QString &gameId) const;

    // The game whose mods are in this folder right now, under whatever path it is reached, or "".
    QString deployedGameAt(const QString &folder) const;

    // Helpers exposed for testing & reuse by StoreClient / PackSync.
    static QString sha256File(const QString &path);

    // For a mod's installer: which files of the game and of the pack's other mods are there.
    FomodFileState fileStates(const GameEntry &game, const QString &profileName, const QString &exceptMod) const;
    static QString resolveCaseInsensitivePath(const QString &rootDir, const QString &relativePath);
    // Removes the folders a file was in, up to but not including root, as long as they are empty.
    static void removeEmptyParents(const QString &filePath, const QString &root);

    static QString findUnrealPaksDir(const QString &installPath);
    static QString findUnrealWin64Dir(const QString &installPath);
    static QString sanitizeModId(const QString &raw);
    // What a download's name says about the mod in it. Nexus calls a file downloaded by hand
    // "Cyber Engine Tweaks-107-1-39-2-1765432100": version 1.39.2 of its mod 107. Others are
    // mostly "red4ext-1.32.1" or "mod_settings_v0.2.39".
    struct FileName {
        QString key;     // the name as written, without the version
        QString name;    // for people
        QString version; // "" when the name has none
        QString nexusModId;
        // The same for every version of it, so that a newer one takes the place of the one before.
        QString id() const { return sanitizeModId(nexusModId.isEmpty() ? key : key + "-" + nexusModId); }
    };
    static FileName readFileName(const QString &stem); // a name without its ending
    // The folder under Documents/My Games of a Bethesda game, such as "Fallout4", or "" for other games.
    static QString myGamesFolder(const GameEntry &game);
    // The script extender of a Bethesda game, or nullptr.
    static const ScriptExtender *scriptExtenderFor(const GameEntry &game);
    static FileName readFileName(const QFileInfo &path);
    // What a mod is called when nothing else says so.
    static QString nameFromPath(const QFileInfo &path) { return readFileName(path).name; }
    // Text from a stranger as one plain line: no markup, control characters or more than maxLength.
    static QString plainText(const QString &text, int maxLength);
    // By its extension. Wide, so ask it only about files a mod brought or a pack lists as settings.
    static bool isSettingsFile(const QString &path);

    // Unpacks an archive from a stranger. It stops when that takes far more room than it should,
    // and leaves nothing but plain files and folders.
    enum class Unpacked { Yes, Damaged, TooBig, DiskFull };
    static Unpacked unpack(const QString &archivePath, const QString &destDir);
    static bool extractArchive(const QString &archivePath, const QString &destDir, QString *error = nullptr); // the same, in words

    // Settings that came with a pack are one entry in the mod list, staged under the paths they
    // have in the game folder. No Thunderstore package can have an id that starts like this.
    static QString packSettingsPrefix() { return QStringLiteral("modbox.settings."); }

private:
    QString m_dataRoot;

    // True for a link Modbox put into a game folder, false for files and the user's own links.
    bool isOurLink(const QFileInfo &file) const;

    // Paths in here as they are written down: relative to the data folder, which may move.
    QString toStored(const QString &path) const;
    QString fromStored(const QString &gameId, const QString &path) const;

    static ProfileEntry *profileToChange(GameModState &state, const QString &name, QString *error);
    static bool isBuiltIn(const QString &profileName);

    // Everything below expects the caller to hold the game's lock.

    // A game has one deployment record, named by its id, plus one for every earlier install folder
    // that went missing with mods in it (id~2 and up). Originals are kept under the same name.
    QStringList recordKeys(const QString &gameId) const;
    bool setAside(const QString &gameId) const;
    // Where the mods of a record are now, or "" when that folder is gone.
    QString recordedFolder(const GameEntry &game, const QJsonObject &record) const;

    DeployResult restoreGame(const GameEntry &game, bool unpatchProton) const;
    DeployResult restoreFolder(const GameEntry &game, const QString &key, const QJsonObject &record, const QString &folder, QStringList *staged) const;
    // Undoes other games that have mods in this game's folder: one folder can be listed twice, from
    // a store and by hand.
    DeployResult restoreOthers(const GameEntry &game) const;
    static DeployResult addNotice(DeployResult res, const QString &notice);
    QStringList deployedOverrides(const GameEntry &game) const;

    static QString balatroMods(const GameEntry &game);
    QString linkBalatroMods(const GameEntry &game, const QStringList &files, QJsonObject *record, QStringList *notices) const;

    static QString creationEnginePluginsTxt(const GameEntry &game, bool *usesAsteriskOut = nullptr);
    // Puts the .pak files of these mods where Baldur's Gate 3 looks for them and plans its list of mods.
    struct Bg3Plan {
        QString listPath;
        QByteArray list; // Empty if it stays as it is
        QString error;
    };
    Bg3Plan planBg3(const GameEntry &game, const QList<ModEntry> &mods, QJsonObject *record, QStringList *notices) const;
    static bool revertBg3List(const QJsonObject &record);
    struct PluginsTxtPlan {
        QString path;
        bool created = false;
        bool hasChanges = false;
        QJsonArray entries; // {"line", "previous"}: what Modbox writes, and what was there
        QStringList lines;
        QStringList byDate; // Plugins in load order, for the games that sort them by the date of the file
        QString notice, error;
    };
    static PluginsTxtPlan planCreationEnginePlugins(const GameEntry &game, const QStringList &filesInOrder, const QMap<QString, QString> &staged = {});
    static bool applyCreationEnginePlugins(const PluginsTxtPlan &plan, QString *error);
    static bool revertCreationEnginePlugins(const QJsonObject &record, QString *error);
    static bool revertPluginList(const QString &path, const QJsonObject &record, QString *error);
    static void datePlugins(const GameEntry &game, const PluginsTxtPlan &plan, const QMap<QString, QString> &staged);

    // Fallout 3, Fallout 4 and Starfield only look at loose files, such as textures, when a setting says so.
    struct LooseFilesPlan {
        QJsonObject record; // {"path", "created", "newSection", "entries": [{"key", "value", "previous"}]}
        QStringList lines;
        QString notice, error;
    };
    static LooseFilesPlan planLooseFiles(const GameEntry &game, const QStringList &files);
    static bool revertLooseFiles(const QJsonObject &record, QString *error);

    // Deletes staged mod folders that no profile and no deployed game uses any more.
    void releaseStaging(const QString &gameId, const QStringList &folders) const;
    QString newStagingFolder(const QString &gameId, const QString &modId, const QString &version) const;
    static bool copyStaged(const QString &from, const QString &to);

    // Settings the user changed outlive an update. rememberShippedSettings() notes what a new mod
    // came with, carrySettings() brings over what differs from that in the older copy, and
    // passOnSettings() what was still changed in the game between the update and the next deploy.
    static void rememberShippedSettings(const QString &folder);
    bool carrySettings(const GameEntry &game, const QString &modId, const QString &from, const QString &to) const;
    void passOnSettings(const GameEntry &game, const QJsonObject &record) const;
    static bool replaceWithCopy(const QString &from, const QString &to);

    // Maps staged files inside stagingDir into normalized relative target paths inside game.installPath.
    static QHash<QString, QString> computeFileMapping(const GameEntry &game,
                                                      const QString &modId,
                                                      const QString &stagingDir,
                                                      QString *detectedKindOut);
};
