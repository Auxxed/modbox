#include "deployer.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "gamediscovery.h"
#include "protonbridge.h"

namespace {

constexpr int kMaxProfileName = 40;

bool isArchivePath(const QString &path) {
    const QString lower = path.toLower();
    return lower.endsWith(".zip") || lower.endsWith(".r2z") || lower.endsWith(".7z")
        || lower.endsWith(".rar") || lower.endsWith(".tar.gz") || lower.endsWith(".tgz")
        || lower.endsWith(".tar.xz") || lower.endsWith(".tar.zst") || lower.endsWith(".tar");
}

bool isSafeRelativePath(const QString &rel) {
    if (rel.isEmpty() || QDir::isAbsolutePath(rel))
        return false;
    const QString clean = QDir::cleanPath(rel);
    if (clean == "." || clean == ".." || clean.startsWith("../") || clean.contains("/../"))
        return false;
    return true;
}

bool copyDirRecursive(const QString &srcDir, const QString &dstDir, QString *error) {
    QDir src(srcDir);
    if (!src.exists()) {
        if (error)
            *error = QStringLiteral("Source directory does not exist: ") + srcDir;
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (error)
            *error = QStringLiteral("Cannot create staging directory: ") + dstDir;
        return false;
    }
    QDirIterator it(srcDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString srcFile = it.next();
        const QString rel = src.relativeFilePath(srcFile);
        if (!isSafeRelativePath(rel))
            continue;
        const QString dstFile = dstDir + "/" + rel;
        QDir().mkpath(QFileInfo(dstFile).absolutePath());
        QFile::remove(dstFile);
        if (!QFile::copy(srcFile, dstFile)) {
            if (error)
                *error = QStringLiteral("Failed to copy file into staging: ") + rel;
            return false;
        }
    }
    return true;
}

bool isMetadataBoilerplateFile(const QString &rel) {
    const QString lower = rel.toLower();
    return lower == "manifest.json" || lower == "icon.png" || lower == "readme.md"
        || lower == "changelog.md" || lower == "license" || lower == "license.txt";
}

// Waits until a file or folder is really on the disk.
bool flushToDisk(const QString &path) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

// Moves a file (or a symlink itself) and replaces whatever is at the destination in one step, so
// a crash leaves either the old or the new file there, never half of one.
bool moveFile(const QString &from, const QString &to) {
    QDir().mkpath(QFileInfo(to).absolutePath());
    const QByteArray toName = QFile::encodeName(to);
    if (std::rename(QFile::encodeName(from).constData(), toName.constData()) == 0)
        return true;
    if (errno != EXDEV)
        return false;
    // The game is on another drive than Modbox's data: copy next to the destination first.
    const QString part = to + ".modbox-part";
    QFile::remove(part);
    const QFileInfo info(from);
    if (info.isSymLink() ? !QFile::link(info.readSymLink(), part) : !QFile::copy(from, part))
        return false;
    if (!info.isSymLink()) {
        QFile copied(part);
        if (copied.open(QIODevice::ReadOnly | QIODevice::ExistingOnly))
            copied.setFileTime(info.lastModified(), QFileDevice::FileModificationTime);
    }
    // The original goes only once the copy would survive a power cut.
    if ((!info.isSymLink() && !flushToDisk(part)) || std::rename(QFile::encodeName(part).constData(), toName.constData()) != 0) {
        QFile::remove(part);
        return false;
    }
    flushToDisk(QFileInfo(to).absolutePath());
    return QFile::remove(from);
}

// Puts a finished folder in place of an older one. `aside` is where the old one ends up.
bool replaceFolder(const QString &from, const QString &to, const QString &aside) {
    if (!QFileInfo::exists(to))
        return QDir().rename(from, to);
    const QByteArray fromName = QFile::encodeName(from), toName = QFile::encodeName(to);
    if (::renameat2(AT_FDCWD, fromName.constData(), AT_FDCWD, toName.constData(), RENAME_EXCHANGE) == 0)
        return true;
    // Some file systems can't swap two folders in one step.
    if (!QDir().rename(to, aside))
        return false;
    if (QDir().rename(from, to))
        return true;
    QDir().rename(aside, to);
    return false;
}

QString antiCheatRefusal(const GameEntry &game) {
    return QStringLiteral("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your account banned.").arg(game.title);
}

// Held while a game folder is being changed: the app and the bar plugin's `modbox` command must not
// rearrange one game at the same time. The kernel lets go of it when a process dies, however it dies.
class GameLock {
public:
    explicit GameLock(const QString &path) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        m_fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        const QDeadlineTimer deadline(2000);
        while (m_fd >= 0 && !(m_held = ::flock(m_fd, LOCK_EX | LOCK_NB) == 0) && !deadline.hasExpired())
            QThread::msleep(50);
    }
    ~GameLock() {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Q_DISABLE_COPY_MOVE(GameLock)

    bool held(const GameEntry &game, QString *error) const {
        if (m_held)
            return true;
        *error = m_fd < 0 ? QStringLiteral("Cannot write to Modbox's data folder, so the game was left alone.")
                          : QStringLiteral("Modbox is already changing %1. Try again in a moment.").arg(game.title);
        return false;
    }

private:
    int m_fd = -1;
    bool m_held = false;
};

// Gives every mod the same spelling of a folder: the game's own, or else the first mod's. On
// Linux "Mods" and "mods" are two folders, and the game would only look into one of them.
class TargetPaths {
public:
    explicit TargetPaths(const QString &gameRoot) : m_gameRoot(gameRoot) {}

    QString resolve(const QString &relative) {
        QString path;
        for (const QString &part : Deployer::resolveCaseInsensitivePath(m_gameRoot, relative).split('/')) {
            const QString wanted = path.isEmpty() ? part : path + "/" + part;
            auto known = m_spelling.constFind(wanted.toLower());
            if (known == m_spelling.constEnd())
                known = m_spelling.insert(wanted.toLower(), wanted);
            path = *known;
        }
        return path;
    }

private:
    QString m_gameRoot;
    QHash<QString, QString> m_spelling;
};

QJsonObject readJsonObject(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// Removes a tree of folders, as long as there is nothing else in it.
void removeEmptyFolders(const QString &root) {
    QStringList folders{root};
    QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext())
        folders << it.next();
    std::sort(folders.begin(), folders.end(), std::greater<>()); // the ones inside first
    for (const QString &folder : std::as_const(folders))
        QDir().rmdir(folder);
}

// Whether any of a game's recorded links is in this folder.
bool hasLinksOf(const QString &gameId, const QJsonObject &record, const QString &folder) {
    for (const QJsonValue &v : record.value("deployed").toArray()) {
        const QFileInfo file(folder + "/" + v.toString());
        if (file.isSymLink() && QDir::cleanPath(file.symLinkTarget()).contains("/staging/" + gameId + "/"))
            return true;
    }
    return false;
}

} // namespace

ProfileEntry *GameModState::findProfile(const QString &name) {
    for (ProfileEntry &p : profiles) {
        if (p.name.compare(name, Qt::CaseInsensitive) == 0)
            return &p;
    }
    return nullptr;
}

const ProfileEntry *GameModState::findProfile(const QString &name) const {
    for (const ProfileEntry &p : profiles) {
        if (p.name.compare(name, Qt::CaseInsensitive) == 0)
            return &p;
    }
    return nullptr;
}

QString GameModState::profileFingerprint(const ProfileEntry &profile) {
    if (profile.isVanilla)
        return QStringLiteral("vanilla");
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(profile.name.toUtf8());
    QList<ModEntry> sorted = profile.mods;
    std::sort(sorted.begin(), sorted.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });
    for (const ModEntry &m : sorted) {
        h.addData("|");
        h.addData(m.id.toUtf8());
        h.addData(m.enabled ? ":1:" : ":0:");
        h.addData(QByteArray::number(m.priority));
        h.addData(m.version.toUtf8());
    }
    return QString::fromLatin1(h.result().toHex().left(16));
}

bool GameModState::needsDeploy() const {
    const ProfileEntry *active = findProfile(activeProfile);
    if (!active)
        return false;
    if (deployedProfile.isEmpty()) {
        // Fresh game with zero enabled mods doesn't need an action yet.
        if (active->isVanilla)
            return false;
        for (const ModEntry &m : active->mods) {
            if (m.enabled)
                return true;
        }
        return false;
    }
    if (deployedProfile != activeProfile)
        return true;
    return deployedFingerprint != profileFingerprint(*active);
}

QJsonObject GameModState::toJson() const {
    QJsonArray profArr;
    for (const ProfileEntry &p : profiles)
        profArr.append(p.toJson());
    return {
        {"gameId", gameId},
        {"activeProfile", activeProfile},
        {"lastModdedProfile", lastModdedProfile},
        {"deployedProfile", deployedProfile},
        {"deployedFingerprint", deployedFingerprint},
        {"setupCompleted", setupCompleted},
        {"launchOptionSet", launchOptionSet},
        {"thunderstoreSlugOverride", thunderstoreSlugOverride},
        {"nexusDomainOverride", nexusDomainOverride},
        {"loaderTypeOverride", loaderTypeOverride},
        {"customLaunchCommand", customLaunchCommand},
        {"profiles", profArr},
    };
}

GameModState GameModState::fromJson(const QJsonObject &obj) {
    GameModState s;
    s.gameId = obj.value("gameId").toString();
    s.activeProfile = obj.value("activeProfile").toString("Default");
    s.lastModdedProfile = obj.value("lastModdedProfile").toString();
    s.deployedProfile = obj.value("deployedProfile").toString();
    s.deployedFingerprint = obj.value("deployedFingerprint").toString();
    s.setupCompleted = obj.value("setupCompleted").toBool(false);
    s.launchOptionSet = obj.value("launchOptionSet").toBool(false);
    s.thunderstoreSlugOverride = obj.value("thunderstoreSlugOverride").toString();
    s.nexusDomainOverride = obj.value("nexusDomainOverride").toString();
    s.loaderTypeOverride = obj.value("loaderTypeOverride").toString();
    s.customLaunchCommand = obj.value("customLaunchCommand").toString();
    for (const QJsonValue &v : obj.value("profiles").toArray())
        s.profiles.append(ProfileEntry::fromJson(v.toObject()));
    return s;
}

Deployer::Deployer(const QString &dataRoot)
    : m_dataRoot(dataRoot.isEmpty()
                     ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                     : dataRoot) {
    if (m_dataRoot.isEmpty())
        m_dataRoot = QDir::homePath() + "/.local/share/modbox";
    // Links in game folders point in here, so a relative path would break them.
    m_dataRoot = QDir::cleanPath(QDir(m_dataRoot).absolutePath());
}

QString Deployer::stagingRoot(const QString &gameId) const {
    return m_dataRoot + "/staging/" + gameId;
}

QString Deployer::backupRoot(const QString &gameId) const {
    return m_dataRoot + "/backups/" + gameId;
}

QString Deployer::deploymentRecordPath(const QString &gameId) const {
    return m_dataRoot + "/deployments/" + gameId + ".json";
}

QString Deployer::stateFilePath(const QString &gameId) const {
    return m_dataRoot + "/state/" + gameId + ".json";
}

QString Deployer::sanitizeModId(const QString &raw) {
    QString out;
    for (const QChar c : raw) {
        if (c.isLetterOrNumber() || c == '-' || c == '_' || c == '.')
            out.append(c);
        else if (c == ' ' || c == '/')
            out.append('-');
    }
    while (out.startsWith('.') || out.startsWith('-'))
        out.remove(0, 1);
    return out.isEmpty() ? QStringLiteral("mod") : out;
}

QString Deployer::sha256File(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return {};
    return QString::fromLatin1(hash.result().toHex());
}

QString Deployer::resolveCaseInsensitivePath(const QString &rootDir, const QString &relativePath) {
    const QStringList parts = QDir::cleanPath(relativePath).split('/', Qt::SkipEmptyParts);
    QString current = QDir::cleanPath(rootDir);
    QStringList resolved;

    for (const QString &part : parts) {
        QDir dir(current);
        QString matched = part;
        if (dir.exists()) {
            const QStringList entries = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            if (!entries.contains(part)) {
                for (const QString &entry : entries) {
                    if (entry.compare(part, Qt::CaseInsensitive) == 0) {
                        matched = entry;
                        break;
                    }
                }
            }
        }
        resolved << matched;
        current += "/" + matched;
    }
    return resolved.join('/');
}

void Deployer::removeEmptyParents(const QString &filePath, const QString &root) {
    // Steam or the game can remove these folders at the same moment, so one that is already gone
    // counts as removed and the walk only ever goes up.
    const QString inside = QDir::cleanPath(root) + "/";
    QString folder = QFileInfo(QDir::cleanPath(filePath)).path();
    for (; folder.startsWith(inside); folder = QFileInfo(folder).path()) {
        if (!QDir().rmdir(folder) && QFileInfo::exists(folder))
            break;
    }
}

QString Deployer::findUnrealPaksDir(const QString &installPath) {
    QDir root(installPath);
    if (!root.exists())
        return {};
    for (const QString &sub : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (sub == "Engine")
            continue;
        if (QDir(root.filePath(sub + "/Content/Paks")).exists())
            return sub + "/Content/Paks";
    }
    return {};
}

QString Deployer::findUnrealWin64Dir(const QString &installPath) {
    QDir root(installPath);
    if (!root.exists())
        return {};
    for (const QString &sub : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (sub == "Engine")
            continue;
        if (QDir(root.filePath(sub + "/Binaries/Win64")).exists())
            return sub + "/Binaries/Win64";
    }
    return {};
}

bool Deployer::extractArchive(const QString &archivePath, const QString &destDir, QString *error) {
    QDir().mkpath(destDir);

    auto runTool = [&](const QString &program, const QStringList &args, QString *stderrOut) {
        QProcess proc;
        proc.start(program, args);
        if (!proc.waitForStarted(5000))
            return false;
        if (!proc.waitForFinished(120000)) {
            proc.kill();
            proc.waitForFinished();
            return false;
        }
        if (stderrOut)
            *stderrOut = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
    };

    QString toolErr;
    const QString lower = archivePath.toLower();
    bool ok = false;
    if (lower.endsWith(".7z") || lower.endsWith(".rar")) {
        if (!QStandardPaths::findExecutable("7z").isEmpty())
            ok = runTool("7z", {"x", "-y", "-o" + destDir, archivePath}, &toolErr);
        if (!ok && !QStandardPaths::findExecutable("bsdtar").isEmpty())
            ok = runTool("bsdtar", {"-xf", archivePath, "-C", destDir}, &toolErr);
    } else {
        if (!QStandardPaths::findExecutable("bsdtar").isEmpty())
            ok = runTool("bsdtar", {"-xf", archivePath, "-C", destDir}, &toolErr);
        if (!ok && !QStandardPaths::findExecutable("unzip").isEmpty())
            ok = runTool("unzip", {"-o", "-q", archivePath, "-d", destDir}, &toolErr);
    }

    if (!ok) {
        if (error)
            *error = QStringLiteral("Failed to extract archive (%1): %2").arg(QFileInfo(archivePath).fileName(), toolErr);
        return false;
    }

    // Mods are plain files. A link in an archive could read or overwrite the user's own files once
    // it sits in the game folder, so none survive, hidden ones included.
    QStringList unwanted;
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString entry = it.next();
        const QFileInfo fi(entry);
        if (fi.isSymLink() || (!fi.isDir() && !fi.isFile()))
            unwanted << entry;
    }
    for (const QString &entry : std::as_const(unwanted)) {
        if (!QFile::remove(entry)) {
            if (error)
                *error = QStringLiteral("Archive contains a link that can't be removed: ") + QFileInfo(entry).fileName();
            return false;
        }
    }
    return true;
}

GameModState Deployer::loadState(const QString &gameId) const {
    GameModState state;
    state.gameId = gameId;

    QFile file(stateFilePath(gameId));
    if (file.open(QIODevice::ReadOnly)) {
        state = GameModState::fromJson(QJsonDocument::fromJson(file.readAll()).object());
        if (state.gameId.isEmpty())
            state.gameId = gameId;
    }

    if (!state.findProfile("Vanilla")) {
        ProfileEntry vanilla;
        vanilla.name = QStringLiteral("Vanilla");
        vanilla.isVanilla = true;
        state.profiles.prepend(vanilla);
    }
    if (!state.findProfile("Default")) {
        ProfileEntry def;
        def.name = QStringLiteral("Default");
        def.isVanilla = false;
        state.profiles.append(def);
    }
    if (!state.findProfile(state.activeProfile))
        state.activeProfile = QStringLiteral("Default");

    for (ProfileEntry &p : state.profiles)
        recomputeConflicts(&p);

    return state;
}

bool Deployer::saveState(const GameModState &state, QString *error) const {
    const QString path = stateFilePath(state.gameId);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("Cannot save state file: ") + out.errorString();
        return false;
    }
    out.write(QJsonDocument(state.toJson()).toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Cannot commit state file: ") + out.errorString();
        return false;
    }
    return true;
}

bool Deployer::isBuiltIn(const QString &profileName) {
    return profileName.compare("Vanilla", Qt::CaseInsensitive) == 0 || profileName.compare("Default", Qt::CaseInsensitive) == 0;
}

bool Deployer::isFreeName(const GameModState &state, const QString &name, QString *error) {
    // The names Vanilla and Default are shown under, and that the command line takes for them.
    const QStringList shown{"Original", "Modded", tr("Original (no mods)"), tr("Modded")};
    QString problem;
    if (name.isEmpty())
        problem = tr("Give the pack a name.");
    else if (name.size() > kMaxProfileName)
        problem = tr("That name is too long. Use %1 characters or fewer.").arg(kMaxProfileName);
    else if (isBuiltIn(name) || shown.contains(name, Qt::CaseInsensitive) || state.findProfile(name))
        problem = tr("There is already a pack called %1.").arg(name);
    if (!problem.isEmpty() && error)
        *error = problem;
    return problem.isEmpty();
}

bool Deployer::createProfile(const QString &gameId, const QString &name, const QString &cloneFrom, QString *error) const {
    const QString trimmed = name.trimmed();
    GameModState state = loadState(gameId);
    if (!isFreeName(state, trimmed, error))
        return false;
    ProfileEntry created;
    created.name = trimmed;
    created.isVanilla = false;
    if (!cloneFrom.isEmpty()) {
        if (const ProfileEntry *src = state.findProfile(cloneFrom)) {
            created.mods = src->mods;
            created.dllOverrides = src->dllOverrides;
        }
    }
    state.profiles.append(created);
    state.activeProfile = trimmed;
    return saveState(state, error);
}

bool Deployer::renameProfile(const QString &gameId, const QString &from, const QString &to, QString *error) const {
    GameEntry game;
    game.title = gameId;
    QString busy;
    const GameLock lock(stateFilePath(gameId) + ".lock");
    if (!lock.held(game, error ? error : &busy))
        return false;

    GameModState state = loadState(gameId);
    ProfileEntry *profile = state.findProfile(from);
    if (!profile || isBuiltIn(profile->name)) {
        if (error)
            *error = profile ? tr("Default and Vanilla can't be renamed.") : tr("There is no pack called %1.").arg(from);
        return false;
    }
    const QString old = profile->name, name = to.trimmed();
    // Its own name is free to it, so its letter case can change.
    if (old.compare(name, Qt::CaseInsensitive) != 0 && !isFreeName(state, name, error))
        return false;

    // The name is part of the fingerprint. Mods that are in the game stay up to date.
    const bool isUpToDate = state.deployedFingerprint == GameModState::profileFingerprint(*profile);
    profile->name = name;
    if (isUpToDate)
        state.deployedFingerprint = GameModState::profileFingerprint(*profile);
    for (QString *mention : {&state.activeProfile, &state.deployedProfile, &state.lastModdedProfile}) {
        if (mention->compare(old, Qt::CaseInsensitive) == 0)
            *mention = name;
    }
    if (!saveState(state, error))
        return false;

    // Only a note in the record: undoing goes by its files, so failing to write it does no harm.
    const QString recordPath = deploymentRecordPath(gameId);
    QJsonObject record = readJsonObject(recordPath);
    if (record.value("profile").toString().compare(old, Qt::CaseInsensitive) == 0) {
        record.insert("profile", name);
        const QByteArray json = QJsonDocument(record).toJson(QJsonDocument::Indented);
        QSaveFile out(recordPath);
        out.setDirectWriteFallback(false);
        if (out.open(QIODevice::WriteOnly) && out.write(json) == json.size())
            out.commit();
    }
    return true;
}

bool Deployer::deleteProfile(const QString &gameId, const QString &name, QString *error) const {
    GameModState state = loadState(gameId);
    if (name.compare("Vanilla", Qt::CaseInsensitive) == 0 || name.compare("Default", Qt::CaseInsensitive) == 0) {
        if (error)
            *error = QStringLiteral("Built-in profiles (Vanilla and Default) cannot be deleted.");
        return false;
    }
    for (int i = 0; i < state.profiles.size(); ++i) {
        if (state.profiles[i].name.compare(name, Qt::CaseInsensitive) == 0) {
            QStringList staged;
            for (const ModEntry &m : state.profiles[i].mods)
                staged << m.stagingPath;
            state.profiles.removeAt(i);
            if (state.activeProfile.compare(name, Qt::CaseInsensitive) == 0)
                state.activeProfile = QStringLiteral("Default");
            if (!saveState(state, error))
                return false;
            releaseStaging(gameId, staged);
            return true;
        }
    }
    if (error)
        *error = QStringLiteral("Profile not found: ") + name;
    return false;
}

bool Deployer::setActiveProfile(const QString &gameId, const QString &name, QString *error) const {
    GameModState state = loadState(gameId);
    ProfileEntry *p = state.findProfile(name);
    if (!p) {
        if (error)
            *error = QStringLiteral("Profile not found: ") + name;
        return false;
    }
    if (const ProfileEntry *previous = state.findProfile(state.activeProfile); p->isVanilla && previous && !previous->isVanilla)
        state.lastModdedProfile = previous->name;
    state.activeProfile = p->name;
    return saveState(state, error);
}

QHash<QString, QString> Deployer::computeFileMapping(const GameEntry &game,
                                                     const QString &modId,
                                                     const QString &stagingDir,
                                                     QString *detectedKindOut) {
    QHash<QString, QString> map; // relative staged path -> relative target path inside game.installPath
    QDir root(stagingDir);

    QStringList stagedFiles;
    QDirIterator it(stagingDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString rel = root.relativeFilePath(it.next());
        if (isSafeRelativePath(rel))
            stagedFiles << rel;
    }
    stagedFiles.sort();

    if (modId.startsWith(packSettingsPrefix())) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("settings");
        for (const QString &f : stagedFiles)
            map.insert(f, f);
        return map;
    }

    // Detect BepInExPack root wrapper (Thunderstore standard for BepInExPack).
    QString packPrefix;
    for (const QString &f : stagedFiles) {
        if (f.startsWith("BepInExPack/", Qt::CaseInsensitive)) {
            packPrefix = f.left(QStringLiteral("BepInExPack/").size());
            break;
        }
        const int idx = f.indexOf("/BepInEx/", Qt::CaseInsensitive);
        if (idx > 0 && f.left(idx).startsWith("BepInExPack", Qt::CaseInsensitive)) {
            packPrefix = f.left(idx + 1);
            break;
        }
    }

    if (!packPrefix.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bepinex");
        for (const QString &f : stagedFiles) {
            if (!f.startsWith(packPrefix, Qt::CaseInsensitive))
                continue;
            const QString target = f.mid(packPrefix.size());
            if (isSafeRelativePath(target))
                map.insert(f, target);
        }
        return map;
    }

    const QString unrealPaks = findUnrealPaksDir(game.installPath);
    const QString unrealWin64 = findUnrealWin64Dir(game.installPath);
    auto stagedHas = [&](const QString &path) { return stagedFiles.contains(path, Qt::CaseInsensitive); };

    // BepInEx's own release zip: its DLL has to sit next to the game's exe to load at all.
    if (stagedHas("winhttp.dll") && stagedHas("doorstop_config.ini")) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bepinex");
        for (const QString &f : stagedFiles) {
            if (!isMetadataBoilerplateFile(f) && f.compare("changelog.txt", Qt::CaseInsensitive) != 0)
                map.insert(f, f);
        }
        return map;
    }

    // MelonLoader itself, which also loads through a DLL next to the exe.
    const bool hasMelonLoaderFiles = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
        return f.startsWith("MelonLoader/", Qt::CaseInsensitive);
    });
    if (hasMelonLoaderFiles && (stagedHas("version.dll") || stagedHas("winhttp.dll"))) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("melonloader");
        for (const QString &f : stagedFiles) {
            if (!isMetadataBoilerplateFile(f) && f.compare("NOTICE.txt", Qt::CaseInsensitive) != 0)
                map.insert(f, f);
        }
        return map;
    }

    // MelonLoader mods, placed the way r2modman does since that is what their authors test with.
    if (game.loaderType == "MelonLoader") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("melonloader");
        static const QHash<QString, QString> folders = {
            {"mods", "Mods"}, {"plugins", "Plugins"}, {"userlibs", "UserLibs"},
            {"userdata", "UserData"}, {"melonloader", "MelonLoader"},
        };
        const QHash<QString, QString> routes = GameDiscovery::communityRoutes(game.thunderstoreSlug);
        if (routes.isEmpty() && stagedHas("manifest.json")) {
            // MelonLoader 0.7 loads a folder per mod, as long as the manifest is in it. The names
            // of the folders inside decide what is a plugin, and their case matters.
            for (const QString &f : stagedFiles) {
                const QString top = f.section('/', 0, 0);
                const QString rest = f.mid(top.size());
                const QString folder = rest.isEmpty() ? QString() : folders.value(top.toLower());
                if (folder == "UserData")
                    map.insert(f, "UserData/" + modId + rest);
                else if (f.compare("manifest.json", Qt::CaseInsensitive) == 0)
                    map.insert(f, "Mods/" + modId + "/manifest.json");
                else if (!isMetadataBoilerplateFile(f))
                    map.insert(f, "Mods/" + modId + "/" + (folder.isEmpty() ? top : folder) + rest);
            }
            return map;
        }
        // Older communities and loose downloads: a folder MelonLoader knows goes where it says,
        // however deep it is, and other files by their extension.
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const QStringList parts = f.split('/');
            QString target;
            for (int i = 0; i + 1 < parts.size() && target.isEmpty(); ++i) {
                const QString folder = folders.value(parts[i].toLower());
                if (!folder.isEmpty())
                    target = folder + "/" + parts.mid(i + 1).join('/');
            }
            const QString name = parts.last();
            for (qsizetype dot = name.indexOf('.'); dot >= 0 && target.isEmpty(); dot = name.indexOf('.', dot + 1)) {
                const QString route = routes.value(name.mid(dot + 1).toLower());
                if (!route.isEmpty())
                    target = route + "/" + name;
            }
            const QString fallback = routes.value(QString(), QStringLiteral("Mods"));
            if (target.isEmpty() && fallback == "Mods")
                target = "Mods/" + name;
            else if (target.isEmpty())
                target = fallback + "/" + modId + "/" + f;
            map.insert(f, target);
        }
        return map;
    }

    // UE4SS itself: the proxy DLL goes next to the shipping exe, with ue4ss/ beside it.
    if (stagedHas("ue4ss/UE4SS.dll") && stagedHas("dwmapi.dll") && !unrealWin64.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        for (const QString &f : stagedFiles) {
            if (!isMetadataBoilerplateFile(f))
                map.insert(f, unrealWin64 + "/" + f);
        }
        return map;
    }

    // Thunderstore's Unreal layout: mod/ is a UE4SS mod, pak/ holds blueprint paks, cfg/ configs.
    const bool thunderstoreUnreal = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
        return f.startsWith("mod/", Qt::CaseInsensitive) || f.startsWith("pak/", Qt::CaseInsensitive);
    });
    if (thunderstoreUnreal && !unrealWin64.isEmpty() && !unrealPaks.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        const QString project = unrealPaks.left(unrealPaks.size() - QStringLiteral("/Content/Paks").size());
        for (const QString &f : stagedFiles) {
            const QString rest = f.mid(4);
            if (f.startsWith("mod/", Qt::CaseInsensitive))
                map.insert(f, unrealWin64 + "/ue4ss/Mods/" + modId + "/" + rest);
            else if (f.startsWith("pak/", Qt::CaseInsensitive))
                map.insert(f, unrealPaks + "/LogicMods/" + modId + "/" + rest);
            else if (f.startsWith("cfg/", Qt::CaseInsensitive))
                map.insert(f, project + "/Config/" + rest);
        }
        return map;
    }

    // Check for Unreal .pak / .utoc / .ucas files.
    bool hasPak = false;
    bool hasUe4ssLua = false;
    bool hasBepInExStructure = false;
    bool hasAsi = false;
    for (const QString &f : stagedFiles) {
        const QString lower = f.toLower();
        if (lower.endsWith(".pak") || lower.endsWith(".utoc") || lower.endsWith(".ucas"))
            hasPak = true;
        if (lower.endsWith("scripts/main.lua") || lower.startsWith("ue4ss/"))
            hasUe4ssLua = true;
        if (lower.startsWith("bepinex/") || lower.startsWith("plugins/") || lower.startsWith("patchers/")
            || lower.startsWith("config/") || lower.startsWith("monomod/")) {
            hasBepInExStructure = true;
        }
        if (lower.endsWith(".asi"))
            hasAsi = true;
    }

    if (hasPak && !unrealPaks.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("unreal_pak");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const QString lower = f.toLower();
            if (lower.endsWith(".pak") || lower.endsWith(".utoc") || lower.endsWith(".ucas")) {
                const QString fileName = QFileInfo(f).fileName();
                map.insert(f, unrealPaks + "/~mods/" + modId + "/" + fileName);
            }
        }
        return map;
    }

    if (hasUe4ssLua && !unrealWin64.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            if (f.startsWith("ue4ss/", Qt::CaseInsensitive))
                map.insert(f, unrealWin64 + "/" + f);
            else
                map.insert(f, unrealWin64 + "/ue4ss/Mods/" + modId + "/" + f);
        }
        return map;
    }

    if (hasBepInExStructure || game.loaderType == "BepInEx") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bepinex");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const QString lower = f.toLower();
            if (lower.startsWith("bepinex/")) {
                map.insert(f, f);
            } else if (lower.startsWith("plugins/") || lower.startsWith("patchers/")
                       || lower.startsWith("config/") || lower.startsWith("monomod/")
                       || lower.startsWith("core/")) {
                map.insert(f, "BepInEx/" + f);
            } else {
                map.insert(f, "BepInEx/plugins/" + modId + "/" + f);
            }
        }
        return map;
    }

    if (hasAsi || game.loaderType == "ASI/DLL") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("asi_dll");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            map.insert(f, f);
        }
        return map;
    }

    if (game.loaderType == "Lovely") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("lovely");
        bool isInjector = false;
        for (const QString &f : stagedFiles) {
            const QString base = QFileInfo(f).fileName().toLower();
            if (base == "version.dll" || base == "winmm.dll") {
                isInjector = true;
                break;
            }
        }
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            if (isInjector) {
                map.insert(f, f);
            } else if (f.startsWith("Mods/", Qt::CaseInsensitive)) {
                map.insert(f, f);
            } else {
                map.insert(f, "Mods/" + modId + "/" + f);
            }
        }
        return map;
    }

    if (game.loaderType == "Recomp") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("recomp");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            if (f.startsWith("mods/", Qt::CaseInsensitive))
                map.insert(f, f);
            else
                map.insert(f, "mods/" + modId + "/" + f);
        }
        return map;
    }

    // Witcher 3 downloads are bare modName/ and dlcName/ folders that belong in mods/ and dlc/.
    if (game.loaderType == "REDengine" && QDir(game.installPath + "/content").exists()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("root");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const QString top = f.section('/', 0, 0).toLower();
            if (f.contains('/') && top.startsWith("mod") && top != "mods")
                map.insert(f, "mods/" + f);
            else if (f.contains('/') && top.startsWith("dlc") && top != "dlc")
                map.insert(f, "dlc/" + f);
            else
                map.insert(f, f);
        }
        return map;
    }

    if (game.loaderType == "SwitchMod") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("switch_mod");
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            map.insert(f, modId + "/" + f);
        }
        return map;
    }

    if (detectedKindOut)
        *detectedKindOut = QStringLiteral("root");
    for (const QString &f : stagedFiles) {
        if (isMetadataBoilerplateFile(f))
            continue;
        map.insert(f, f);
    }
    return map;
}

bool Deployer::installFromPath(const GameEntry &game,
                               const QString &profileName,
                               const QString &localPath,
                               const ModEntry &metadataHint,
                               ModEntry *installedOut,
                               QString *error) const {
    QFileInfo srcInfo(localPath);
    if (!srcInfo.exists()) {
        if (error)
            *error = QStringLiteral("Source path does not exist: ") + localPath;
        return false;
    }
    // Every way to add a mod ends up here: the store, links, packs, dropped files and the command line.
    if (game.modsBlocked) {
        if (error)
            *error = antiCheatRefusal(game);
        return false;
    }

    GameModState state = loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile || profile->isVanilla) {
        if (error)
            *error = QStringLiteral("Cannot install mods into the Vanilla profile. Switch to Default or create a custom profile.");
        return false;
    }

    QString baseName = metadataHint.name.isEmpty() ? srcInfo.completeBaseName() : metadataHint.name;
    QString modId = metadataHint.id.isEmpty() ? sanitizeModId(baseName) : sanitizeModId(metadataHint.id);

    // Unpack to one side first, so a broken download can't damage a copy that works.
    QDir().mkpath(m_dataRoot + "/staging");
    for (const QFileInfo &old : QDir(m_dataRoot + "/staging").entryInfoList({".incoming-*"}, QDir::Dirs | QDir::Hidden)) {
        if (old.lastModified().daysTo(QDateTime::currentDateTime()) > 1)
            QDir(old.absoluteFilePath()).removeRecursively(); // from an install that was cut short
    }
    QTemporaryDir incoming(m_dataRoot + "/staging/.incoming-XXXXXX");
    const QString unpacked = incoming.filePath("mod");
    if (!incoming.isValid() || !QDir().mkpath(unpacked)) {
        if (error)
            *error = QStringLiteral("Cannot create staging directory: ") + m_dataRoot + "/staging";
        return false;
    }

    QString hash;
    if (srcInfo.isDir()) {
        if (!copyDirRecursive(localPath, unpacked, error))
            return false;
    } else if (isArchivePath(localPath)) {
        hash = sha256File(localPath);
        if (!extractArchive(localPath, unpacked, error))
            return false;
    } else {
        hash = sha256File(localPath);
        const QString dst = unpacked + "/" + srcInfo.fileName();
        if (!QFile::copy(localPath, dst)) {
            if (error)
                *error = QStringLiteral("Failed to copy mod file into staging.");
            return false;
        }
    }

    // Parse Thunderstore manifest.json inside the archive if present.
    ModEntry mod = metadataHint;
    mod.id = modId;
    if (mod.name.isEmpty())
        mod.name = baseName;
    if (mod.version.isEmpty())
        mod.version = QStringLiteral("1.0.0");
    if (mod.source.isEmpty())
        mod.source = QStringLiteral("local");
    if (!hash.isEmpty())
        mod.sha256 = hash;

    QFile tsManifest(unpacked + "/manifest.json");
    if (tsManifest.open(QIODevice::ReadOnly)) {
        const QJsonObject mObj = QJsonDocument::fromJson(tsManifest.readAll()).object();
        if (!mObj.isEmpty()) {
            if (mod.name == baseName && !mObj.value("name").toString().isEmpty())
                mod.name = mObj.value("name").toString();
            if (mod.version == "1.0.0" && !mObj.value("version_number").toString().isEmpty())
                mod.version = mObj.value("version_number").toString();
            if (mod.description.isEmpty())
                mod.description = mObj.value("description").toString();
            if (mod.dependencies.isEmpty()) {
                for (const QJsonValue &d : mObj.value("dependencies").toArray())
                    mod.dependencies << d.toString();
            }
        }
    }

    tsManifest.close();

    // Profiles can hold different versions of a mod, so each version has its own folder. '@' never
    // comes out of sanitizeModId, so one mod's folder can't pass for another's.
    const QString stageDir = stagingRoot(game.id) + "/" + modId + "@" + sanitizeModId(mod.version);
    QDir().mkpath(stagingRoot(game.id));
    if (!replaceFolder(unpacked, stageDir, incoming.filePath("replaced"))) {
        if (error)
            *error = QStringLiteral("Cannot create staging directory: ") + stageDir;
        return false;
    }
    mod.stagingPath = stageDir;

    QString detectedKind;
    const QHash<QString, QString> mapping = computeFileMapping(game, mod.id, stageDir, &detectedKind);
    mod.installKind = detectedKind;
    mod.files = mapping.values();
    mod.files.sort();

    // Update existing mod entry if reinstalling/upgrading, otherwise append at highest priority.
    int maxPrio = 0;
    int existingIdx = -1;
    for (int i = 0; i < profile->mods.size(); ++i) {
        maxPrio = std::max(maxPrio, profile->mods[i].priority);
        if (profile->mods[i].id == mod.id)
            existingIdx = i;
    }

    QString previousStaging;
    if (existingIdx >= 0) {
        previousStaging = profile->mods[existingIdx].stagingPath;
        mod.priority = profile->mods[existingIdx].priority;
        mod.enabled = profile->mods[existingIdx].enabled;
        profile->mods[existingIdx] = mod;
    } else {
        mod.priority = maxPrio + 10;
        mod.enabled = true;
        profile->mods.append(mod);
    }

    recomputeConflicts(profile);
    if (!saveState(state, error))
        return false;
    releaseStaging(game.id, {previousStaging});

    if (installedOut)
        *installedOut = mod;
    return true;
}

bool Deployer::setModEnabled(const QString &gameId, const QString &profileName, const QString &modId, bool enabled, QString *error) const {
    GameModState state = loadState(gameId);
    ProfileEntry *p = state.findProfile(profileName);
    if (!p) {
        if (error)
            *error = QStringLiteral("Profile not found: ") + profileName;
        return false;
    }
    for (ModEntry &m : p->mods) {
        if (m.id == modId) {
            m.enabled = enabled;
            recomputeConflicts(p);
            return saveState(state, error);
        }
    }
    if (error)
        *error = QStringLiteral("Mod not found: ") + modId;
    return false;
}

bool Deployer::moveModPriority(const QString &gameId, const QString &profileName, const QString &modId, int delta, QString *error) const {
    GameModState state = loadState(gameId);
    ProfileEntry *p = state.findProfile(profileName);
    if (!p) {
        if (error)
            *error = QStringLiteral("Profile not found: ") + profileName;
        return false;
    }

    // Sort by priority ascending first, swap neighbor, then renumber cleanly.
    std::sort(p->mods.begin(), p->mods.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });
    int idx = -1;
    for (int i = 0; i < p->mods.size(); ++i) {
        if (p->mods[i].id == modId) {
            idx = i;
            break;
        }
    }
    if (idx < 0)
        return false;
    const int target = idx + delta;
    if (target < 0 || target >= p->mods.size())
        return true;

    p->mods.swapItemsAt(idx, target);
    for (int i = 0; i < p->mods.size(); ++i)
        p->mods[i].priority = (i + 1) * 10;

    recomputeConflicts(p);
    return saveState(state, error);
}

bool Deployer::removeMod(const QString &gameId, const QString &profileName, const QString &modId, QString *error) const {
    GameModState state = loadState(gameId);
    ProfileEntry *p = state.findProfile(profileName);
    if (!p) {
        if (error)
            *error = QStringLiteral("Profile not found: ") + profileName;
        return false;
    }
    QStringList staged;
    p->mods.removeIf([&](const ModEntry &m) {
        if (m.id != modId)
            return false;
        staged << m.stagingPath;
        return true;
    });
    if (staged.isEmpty()) {
        if (error)
            *error = QStringLiteral("Mod not found: ") + modId;
        return false;
    }

    recomputeConflicts(p);
    if (!saveState(state, error))
        return false;
    releaseStaging(gameId, staged);
    return true;
}

void Deployer::releaseStaging(const QString &gameId, const QStringList &folders) const {
    // An unreadable state file would make every mod look unused.
    if (QFileInfo::exists(stateFilePath(gameId)) && readJsonObject(stateFilePath(gameId)).isEmpty())
        return;
    QSet<QString> inUse;
    for (const ProfileEntry &profile : loadState(gameId).profiles) {
        for (const ModEntry &m : profile.mods)
            inUse.insert(QDir::cleanPath(m.stagingPath));
    }
    // The game's links still lead to what is deployed; undeploy() releases it once they are gone.
    // Records from before they listed their folders can't tell, so those keep everything.
    const bool deployed = QFileInfo::exists(deploymentRecordPath(gameId));
    const QJsonObject record = readJsonObject(deploymentRecordPath(gameId));
    if (deployed && !record.contains("staging"))
        return;
    for (const QJsonValue &v : record.value("staging").toArray())
        inUse.insert(QDir::cleanPath(v.toString()));

    for (const QString &folder : folders) {
        const QString path = QDir::cleanPath(folder);
        if (!folder.isEmpty() && !inUse.contains(path) && QFileInfo(path).absolutePath() == QDir::cleanPath(stagingRoot(gameId)))
            QDir(path).removeRecursively();
    }
}

void Deployer::recomputeConflicts(ProfileEntry *profile) {
    if (!profile)
        return;
    QHash<QString, QStringList> ownersByPath;
    for (ModEntry &m : profile->mods) {
        m.conflicts.clear();
        if (!m.enabled || m.id.startsWith(packSettingsPrefix())) // Settings replace a mod's defaults on purpose.
            continue;
        for (const QString &f : m.files)
            ownersByPath[f.toLower()].append(m.id);
    }
    for (ModEntry &m : profile->mods) {
        if (!m.enabled)
            continue;
        for (const QString &f : m.files) {
            if (ownersByPath.value(f.toLower()).size() > 1)
                m.conflicts.append(f);
        }
        m.conflicts.removeDuplicates();
    }
}

QString Deployer::deployedFolder(const QString &gameId) const {
    return readJsonObject(deploymentRecordPath(gameId)).value("installPath").toString();
}

QString Deployer::deployedGameAt(const QString &folder) const {
    const QString wanted = QFileInfo(folder).canonicalFilePath();
    if (wanted.isEmpty())
        return {};
    for (const QFileInfo &file : QDir(m_dataRoot + "/deployments").entryInfoList({"*.json"}, QDir::Files)) {
        const QJsonObject record = readJsonObject(file.filePath());
        const QString gameId = record.value("gameId").toString();
        const QString path = record.value("installPath").toString();
        // Records from before they had a path can still be told by the links they left.
        if (path.isEmpty() ? hasLinksOf(gameId, record, wanted) : QFileInfo(path).canonicalFilePath() == wanted)
            return gameId;
    }
    return {};
}

bool Deployer::isOurLink(const QFileInfo &file) const {
    if (!file.isSymLink())
        return false;
    const QString target = QDir::cleanPath(file.symLinkTarget());
    const QString realRoot = QFileInfo(m_dataRoot).canonicalFilePath();
    return target.startsWith(m_dataRoot + "/staging/") || (!realRoot.isEmpty() && target.startsWith(realRoot + "/staging/"));
}

DeployResult Deployer::undeploy(const GameEntry &game, bool unpatchProton) const {
    DeployResult res;
    const GameLock lock(stateFilePath(game.id) + ".lock");
    return lock.held(game, &res.message) ? restoreGame(game, unpatchProton) : res;
}

DeployResult Deployer::restoreGame(const GameEntry &game, bool unpatchProton) const {
    DeployResult res;
    const QString recordPath = deploymentRecordPath(game.id);
    const QDir backups(backupRoot(game.id));
    // Without the game folder (an unplugged drive) there is nothing to restore into, and the
    // record and backups have to wait for it to come back.
    if (!QDir(game.installPath).exists() && (QFileInfo::exists(recordPath) || backups.exists())) {
        res.message = QStringLiteral("Game directory does not exist: ") + game.installPath;
        return res;
    }

    // Remove the links Modbox made. Anything else found there now was put there by the game, Steam
    // or the user.
    const QJsonObject record = readJsonObject(recordPath);
    QStringList staged, failed;
    for (const QJsonValue &v : record.value("staging").toArray())
        staged << v.toString();
    const QString stagingPrefix = QDir::cleanPath(stagingRoot(game.id)) + "/";
    for (const QJsonValue &v : record.value("deployed").toArray()) {
        const QString rel = v.toString();
        if (!isSafeRelativePath(rel))
            continue;
        const QString fullPath = game.installPath + "/" + rel;
        const QFileInfo fi(fullPath);
        if (!fi.isSymLink())
            continue;
        const QString target = QDir::cleanPath(fi.symLinkTarget());
        // A dead link into a staging folder is ours too, from before Modbox's data was moved.
        if (!isOurLink(fi) && (fi.exists() || !target.contains("/staging/" + game.id + "/")))
            continue;
        if (target.startsWith(stagingPrefix))
            staged << stagingPrefix + target.mid(stagingPrefix.size()).section('/', 0, 0);
        if (!QFile::remove(fullPath) && QFileInfo(fullPath).isSymLink())
            failed << rel;
        else if (!record.contains("folders")) // records from before they listed the folders
            removeEmptyParents(fullPath, game.installPath);
    }

    // Put the originals back. The backup folder itself says which, so even a deploy that died
    // before finishing its record gets undone.
    QStringList originals;
    QDirIterator it(backups.path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo entry(it.next());
        if (entry.isSymLink() || !entry.isDir())
            originals << backups.relativeFilePath(entry.filePath());
    }
    for (const QString &rel : std::as_const(originals)) {
        const QString bakPath = backups.filePath(rel);
        const QString origPath = game.installPath + "/" + rel;
        const QFileInfo now(origPath);
        // Where Steam or the game wrote a newer file since, the one set aside is out of date.
        const bool outdated = (now.exists() || now.isSymLink()) && !isOurLink(now);
        if (!(outdated || rel.endsWith(".modbox-part") ? QFile::remove(bakPath) : moveFile(bakPath, origPath)))
            failed << rel;
    }
    if (!failed.isEmpty()) {
        // The record and the backups stay, so trying again finishes the job.
        res.message = QStringLiteral("Couldn't restore %1 in the game folder. Check that you can write there and try again.").arg(failed.first());
        return res;
    }

    // Folders go when Modbox made them and nothing else has moved in. The game's own stay, even empty.
    QStringList folders;
    for (const QJsonValue &v : record.value("folders").toArray())
        folders << v.toString();
    std::sort(folders.begin(), folders.end(), std::greater<>()); // the ones inside first
    for (const QString &rel : std::as_const(folders)) {
        if (isSafeRelativePath(rel))
            QDir().rmdir(game.installPath + "/" + rel);
    }
    removeEmptyFolders(backups.path());
    QFile::remove(recordPath);

    QString protonError;
    if (unpatchProton && !game.protonPrefix.isEmpty())
        ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg", game.id, &protonError);

    GameModState state = loadState(game.id);
    if (!state.deployedProfile.isEmpty() || !state.deployedFingerprint.isEmpty()) {
        state.deployedProfile.clear();
        state.deployedFingerprint.clear();
        saveState(state);
    }
    staged.removeDuplicates();
    releaseStaging(game.id, staged);

    res.ok = true;
    res.message = QStringLiteral("Restored clean vanilla game directory.");
    if (!protonError.isEmpty())
        res.message += "\n" + protonError;
    return res;
}

DeployResult Deployer::deployProfile(const GameEntry &game, const QString &profileName, bool autoPatchProton) const {
    DeployResult res;
    if (!QDir(game.installPath).exists()) {
        res.message = QStringLiteral("Game directory does not exist: ") + game.installPath;
        return res;
    }
    if (!loadState(game.id).findProfile(profileName)) {
        res.message = QStringLiteral("Profile not found: ") + profileName;
        return res;
    }

    const GameLock lock(stateFilePath(game.id) + ".lock");
    if (!lock.held(game, &res.message))
        return res;

    // Always start from a clean slate so removed/disabled mods leave zero stale symlinks.
    const DeployResult clean = restoreGame(game, game.modsBlocked);
    if (!clean.ok)
        return clean;

    GameModState state = loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile) {
        res.message = QStringLiteral("Profile not found: ") + profileName;
        return res;
    }

    state.activeProfile = profile->name;

    QString protonError;
    if (profile->isVanilla) {
        if (autoPatchProton && !game.protonPrefix.isEmpty())
            ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg", game.id, &protonError);
        state.deployedProfile = profile->name;
        state.deployedFingerprint = GameModState::profileFingerprint(*profile);
        saveState(state);
        res.ok = true;
        res.message = QStringLiteral("Switched to clean Vanilla profile.");
        if (!protonError.isEmpty())
            res.message += "\n" + protonError;
        return res;
    }

    // Sort enabled mods by ascending priority so higher-priority mods overwrite lower ones.
    QList<ModEntry> enabledMods;
    for (const ModEntry &m : profile->mods) {
        if (m.enabled)
            enabledMods.append(m);
    }
    std::sort(enabledMods.begin(), enabledMods.end(), [](const ModEntry &a, const ModEntry &b) {
        return a.priority < b.priority;
    });

    // Mods from before Modbox knew about the game's anti-cheat stay out too, now it is clean.
    if (game.modsBlocked && !enabledMods.isEmpty()) {
        res.message = antiCheatRefusal(game);
        return res;
    }

    // Plan everything before the game folder is touched: target -> staged file.
    QMap<QString, QString> plan;
    TargetPaths targets(game.installPath);
    QJsonArray stagingArr;
    for (const ModEntry &mod : enabledMods) {
        if (!QDir(mod.stagingPath).exists())
            continue;
        stagingArr.append(mod.stagingPath);
        QString detectedKind;
        const QHash<QString, QString> mapping = computeFileMapping(game, mod.id, mod.stagingPath, &detectedKind);
        QStringList stagedFiles = mapping.keys();
        stagedFiles.sort(); // QHash order is random; folder spelling must not be
        for (const QString &stagedFile : std::as_const(stagedFiles)) {
            if (!isSafeRelativePath(mapping.value(stagedFile)))
                continue;
            const QString target = targets.resolve(mapping.value(stagedFile));
            if (!isSafeRelativePath(target))
                continue;
            if (plan.contains(target))
                ++res.conflictsResolved;
            plan.insert(target, mod.stagingPath + "/" + stagedFile);
        }
    }

    QSet<QString> backupSet, newFolders;
    QJsonArray deployedArr, backupArr, foldersArr;
    for (auto planned = plan.cbegin(); planned != plan.cend(); ++planned) {
        deployedArr.append(planned.key());
        const QFileInfo existing(game.installPath + "/" + planned.key());
        if (existing.isDir()) {
            res.message = QStringLiteral("A mod has a file where the game has a folder: ") + planned.key();
            return res;
        }
        // A link that isn't ours is the user's own file, so it is kept like any other.
        if ((existing.exists() || existing.isSymLink()) && !isOurLink(existing)) {
            backupSet.insert(planned.key());
            backupArr.append(planned.key());
        }
        for (QString folder = planned.key().section('/', 0, -2); !folder.isEmpty(); folder = folder.section('/', 0, -2)) {
            if (newFolders.contains(folder) || QFileInfo::exists(game.installPath + "/" + folder))
                break;
            newFolders.insert(folder);
            foldersArr.append(folder);
        }
    }

    // The record goes first. If anything below is cut short, undeploy() knows what to take back.
    const QString recPath = deploymentRecordPath(game.id);
    QDir().mkpath(QFileInfo(recPath).absolutePath());
    QSaveFile recOut(recPath);
    recOut.setDirectWriteFallback(false);
    const QByteArray recJson = QJsonDocument(QJsonObject{
                                                 {"gameId", game.id},
                                                 {"installPath", QDir::cleanPath(QFileInfo(game.installPath).absoluteFilePath())},
                                                 {"profile", profile->name},
                                                 {"deployed", deployedArr},
                                                 {"backups", backupArr},
                                                 {"folders", foldersArr},
                                                 {"staging", stagingArr},
                                             })
                                   .toJson(QJsonDocument::Indented);
    if (!recOut.open(QIODevice::WriteOnly) || recOut.write(recJson) != recJson.size() || !recOut.commit()) {
        res.message = QStringLiteral("Cannot save the record of changed files, so the game was left alone: ") + recOut.errorString();
        return res;
    }

    QString failure;
    for (auto planned = plan.cbegin(); planned != plan.cend() && failure.isEmpty(); ++planned) {
        const QString targetAbs = game.installPath + "/" + planned.key();
        QDir().mkpath(QFileInfo(targetAbs).absolutePath());
        if (backupSet.contains(planned.key())) {
            if (!moveFile(targetAbs, backupRoot(game.id) + "/" + planned.key())) {
                failure = QStringLiteral("Failed to back up vanilla file: ") + planned.key();
                break;
            }
            ++res.backupsCreated;
        } else if (QFileInfo(targetAbs).isSymLink()) {
            QFile::remove(targetAbs);
        }
        if (!QFile::link(planned.value(), targetAbs))
            failure = QStringLiteral("Failed to symlink mod file: ") + planned.key();
    }
    if (!failure.isEmpty()) {
        const DeployResult undone = restoreGame(game, false);
        res.backupsCreated = 0;
        res.message = undone.ok ? failure : failure + "\n" + undone.message;
        return res;
    }

    // For Balatro (Lovely), link Proton's AppData/Roaming/Balatro/Mods to <game>/Mods so Lovely finds all deployed mods.
    if (game.loaderType == "Lovely" && !game.protonPrefix.isEmpty()) {
        const QString roamingBalatro = game.protonPrefix + "/drive_c/users/steamuser/AppData/Roaming/Balatro";
        const QString roamingMods = roamingBalatro + "/Mods";
        const QString localMods = game.installPath + "/Mods";
        QDir().mkpath(roamingBalatro);
        QDir().mkpath(localMods);
        QFileInfo fi(roamingMods);
        if (fi.isSymLink())
            QFile::remove(roamingMods);
        if (!fi.exists())
            QFile::link(localMods, roamingMods);
    }

    // Always keep launch wrapper up-to-date, and optionally patch/revert Proton prefix automatically.
    const ProtonReport proton = ProtonBridge::inspect(game, *profile, m_dataRoot);
    ProtonBridge::writeLaunchWrapper(proton.wrapperScriptPath, game, proton.effectiveOverrides);
    if (autoPatchProton && proton.prefixExists)
        ProtonBridge::patchUserReg(proton.userRegPath, game.id, proton.effectiveOverrides, &protonError);

    state.deployedProfile = profile->name;
    state.deployedFingerprint = GameModState::profileFingerprint(*profile);
    saveState(state);

    res.ok = true;
    res.filesDeployed = plan.size();
    res.message = QStringLiteral("Deployed %1 files for profile '%2'.").arg(res.filesDeployed).arg(profile->name);
    if (!protonError.isEmpty())
        res.message += "\n" + protonError;
    return res;
}
