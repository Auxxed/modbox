#include "deployer.h"

#include "pathsafety.h"
#include "insidepath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <iconv.h>
#include <memory>
#include <sys/stat.h>

#include "baldursgate.h"
#include "filelock.h"
#include "fomod.h"
#include "gamediscovery.h"
#include "gamewatch.h"
#include "loadorder.h"
#include "pluginfile.h"
#include "protonbridge.h"
#include "stardew.h"

namespace {

// Archives come from strangers, so what comes out of them has a ceiling.
constexpr quint64 kUnpackAllowance = 64 * 1024 * 1024; // An archive may unpack to this much...
constexpr qint64 kMaxRatio = 50;                      // ...plus 50 times its own size
constexpr quint64 kMaxEntries = 200000;
const QString kUnfinished = QStringLiteral(".modbox-part"); // After the name of a file that is being written
constexpr qint64 kKeepFree = 1024LL * 1024 * 1024;
constexpr int kUnpackTimeoutMs = 30 * 60 * 1000;

constexpr qint64 kMaxSettingBytes = 8 * 1024 * 1024;
constexpr qint64 kWorthSharing = 1024 * 1024;
constexpr int kMaxProfileName = 40;
constexpr int kMaxIdBytes = 150; // A folder name holds 255, and the version goes in there too

constexpr int kChangeWaitMs = 5000;
constexpr int kInstallWaitMs = 60000; // Another mod may be going in, and a download shouldn't go to waste

// The settings files a mod came with and their hashes, which tell what the user changed since. It
// is hidden, so it never goes into a game.
const QString kShippedSettings = QStringLiteral(".modbox-shipped.json");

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
            *error = Deployer::tr("Can't find %1.").arg(srcDir);
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (error)
            *error = Deployer::tr("Couldn't save the mod's files in %1.").arg(dstDir);
        return false;
    }
    // NoSymLinks is not enough on its own: a link to a directory is followed and the
    // files inside look ordinary. pathStaysInside() rejects those too.
    QDirIterator it(srcDir, QDir::Files | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString srcFile = it.next();
        const QString rel = src.relativeFilePath(srcFile);
        if (!isSafeRelativePath(rel) || !pathStaysInside(srcDir, srcFile))
            continue;
        const QString dstFile = dstDir + "/" + rel;
        QDir().mkpath(QFileInfo(dstFile).absolutePath());
        QFile::remove(dstFile);
        if (!QFile::copy(srcFile, dstFile)) {
            if (error)
                *error = Deployer::tr("Couldn't copy %1.").arg(rel);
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

// Some archives made on Windows have "folder\\file" as the name of a single file.
bool splitWindowsPaths(const QString &folder) {
    QStringList joined;
    QDirIterator it(folder, {"*\\\\*"}, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext())
        joined << it.next();
    for (const QString &path : std::as_const(joined)) {
        const QString parent = QFileInfo(path).absolutePath();
        QString name = QFileInfo(path).fileName().replace('\\', '/');
        while (name.startsWith('/'))
            name.remove(0, 1);
        const QString target = parent + "/" + name;
        if (!isSafeRelativePath(name)) {
            if (!QFile::remove(path))
                return false;
        } else if (QFileInfo::exists(target) || !QDir().mkpath(QFileInfo(target).absolutePath()) || !QFile::rename(path, target)) {
            return false;
        }
    }
    return true;
}

bool isCyberpunk(const GameEntry &game) {
    return game.nexusDomain == "cyberpunk2077" || game.appId == "1091500" || QFileInfo::exists(game.installPath + "/bin/x64/Cyberpunk2077.exe");
}

// Where Cyberpunk 2077 reads this file from, or "" if it doesn't.
QString cyberpunkPlace(const QString &file) {
    static const QSet<QString> read = {"archive", "bin", "engine", "mods", "r6", "red4ext", "tools"};
    const QString lower = file.toLower();
    if (lower.startsWith("archive/pc/patch/")) // Where mods went before the game had a folder for them
        return "archive/pc/mod/" + file.section('/', 3);
    if (file.contains('/') && read.contains(lower.section('/', 0, 0)))
        return file;
    return lower.endsWith(".archive") || lower.endsWith(".xl") ? "archive/pc/mod/" + file.section('/', -1) : QString();
}

// Many downloads put the mod in one more folder, such as "CoolMod-123-1-0/BepInEx/plugins/Cool.dll".
// Takes that folder away when what is in it only makes sense one level up.
void unwrap(const QString &folder, const GameEntry &game) {
    const QDir outer(folder);
    QStringList around;
    QString wrapper;
    for (const QFileInfo &entry : outer.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (entry.isDir() && wrapper.isEmpty())
            wrapper = entry.fileName();
        else if (entry.isDir() || !isMetadataBoilerplateFile(entry.fileName()))
            return;
        else
            around << entry.fileName().toLower();
    }
    static const QSet<QString> known = {"bepinex", "plugins", "patchers", "config", "monomod", "core", "mods", "dlc", "r6", "red4ext", "archive",
                                        "bin", "engine", "ue4ss", "mod", "pak", "cfg", "content", "data", "scripts", "melonloader", "userlibs", "userdata",
                                        "gdweave", "fomod", "returnofmodding", "returnofmoddingpack", "plugins_data"};
    const bool isBethesda = game.loaderType == "CreationEngine";
    const QString lower = wrapper.toLower();
    // The Witcher 3 tells mods by modName and dlcName folders, and a game's own folder says where to go.
    const bool isNamedMod = game.loaderType == "REDengine" && (lower.startsWith("mod") || lower.startsWith("dlc"));
    const bool isStardew = game.loaderType == "SMAPI", isBg3 = game.loaderType == "BG3";
    static const QSet<QString> inBg3 = {"data", "generated", "public", "localization", "video", "nativemods"};
    if (wrapper.isEmpty() || known.contains(lower) || lower.startsWith("bepinexpack") || isNamedMod
        || (isBethesda && isDataFolder(lower)) || (isBg3 && inBg3.contains(lower))
        || (!game.installPath.isEmpty()
            && QFileInfo(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, wrapper)).isDir()))
        return;
    const QDir inner(outer.filePath(wrapper));
    const QFileInfoList inside = inner.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    const bool isStardewMod = isStardew && std::any_of(inside.cbegin(), inside.cend(), [](const QFileInfo &entry) {
        return entry.fileName().compare("manifest.json", Qt::CaseInsensitive) == 0;
    });
    if (isStardewMod) // Each mod of Stardew Valley is a folder
        return;
    const bool isUnreal = game.loaderType == "UE4SS" || game.loaderType == "UnrealPak";
    const bool isRoot = std::any_of(inside.cbegin(), inside.cend(), [&](const QFileInfo &entry) {
        static const QSet<QString> folders = {"bepinex", "plugins", "patchers", "config", "r6", "red4ext", "archive", "bin", "mods", "ue4ss", "mod", "pak",
                                              "melonloader", "gdweave", "returnofmoddingpack"};
        static const QSet<QString> files = {"winhttp.dll", "version.dll", "dwmapi.dll", "winmm.dll", "doorstop_config.ini", "run_bepinex.sh"};
        const QString name = entry.fileName().toLower();
        if (entry.isDir())
            return folders.contains(name) || (isUnreal && name == "scripts") || (isBethesda && (name == "data" || isDataFolder(name)))
                   || (isBg3 && inBg3.contains(name)) || (isStardew && QFileInfo(entry.filePath() + "/manifest.json").isFile());
        return files.contains(name) || name.endsWith(".pak") || name.endsWith(".asi") || (isBethesda && isDataFile(name));
    });
    if (!isRoot)
        return;
    // Under a name nothing inside can have, so a folder with the wrapper's own name fits too.
    const QString aside = folder + "/.modbox-unwrap";
    if (!QDir().rename(inner.absolutePath(), aside))
        return;
    for (const QFileInfo &entry : inside) {
        const QString target = folder + "/" + entry.fileName();
        if (!QFileInfo::exists(target))
            QDir().rename(aside + "/" + entry.fileName(), target);
    }
    QDir(aside).removeRecursively();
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
    const QString part = to + kUnfinished;
    QFile::remove(part);
    const QFileInfo info(from);
    std::error_code failed;
    if (info.isSymLink())
        std::filesystem::copy_symlink(from.toStdString(), part.toStdString(), failed);
    if (info.isSymLink() ? bool(failed) : !QFile::copy(from, part))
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

// For the few files that can't be a link. The same here: it is all there, or not at all.
bool copyFile(const QString &from, const QString &to) {
    const QString part = to + kUnfinished;
    QFile::remove(part);
    if (QFile::copy(from, part) && flushToDisk(part) && std::rename(QFile::encodeName(part).constData(), QFile::encodeName(to).constData()) == 0)
        return true;
    QFile::remove(part);
    return false;
}

QString antiCheatRefusal(const GameEntry &game) {
    return Deployer::tr("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your account banned.").arg(game.title);
}

// Held while a game's mods, packs or folder are being changed: the app and the bar plugin's `modbox`
// command must not rearrange one game at the same time.
class GameLock {
public:
    GameLock(const Deployer &deployer, const QString &gameId, int waitMs = kChangeWaitMs)
        : m_lock(lockPath(deployer, gameId), O_RDWR | O_CREAT, waitMs) {}

    bool held(QString *error) const {
        if (m_lock.held())
            return true;
        if (error)
            *error = m_lock.opened() ? Deployer::tr("Modbox is already changing this game. Try again in a moment.")
                                     : Deployer::tr("Modbox can't write to its own folder, so nothing was changed.");
        return false;
    }

private:
    static QString lockPath(const Deployer &deployer, const QString &gameId) {
        const QString state = deployer.stateFilePath(gameId);
        if (state.isEmpty())
            return {};
        const QString path = state + ".lock";
        QDir().mkpath(QFileInfo(path).absolutePath());
        return path;
    }

    FileLock m_lock;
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

bool writeJson(const QString &path, const QJsonObject &object, QString *error) {
    if (path.isEmpty()) {
        if (error)
            *error = Deployer::tr("Couldn't save your changes: %1").arg(QStringLiteral("invalid path"));
        return false;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    const QByteArray json = QJsonDocument(object).toJson(QJsonDocument::Indented);
    if (out.open(QIODevice::WriteOnly) && out.write(json) == json.size() && out.commit())
        return true;
    if (error)
        *error = Deployer::tr("Couldn't save your changes: %1").arg(out.errorString());
    return false;
}

QStringList strings(const QJsonValue &array) {
    QStringList list;
    for (const QJsonValue &v : array.toArray())
        list << v.toString();
    return list;
}

bool sameContents(const QString &a, const QString &b) {
    const QFileInfo one(a), two(b);
    return one.isFile() && two.isFile() && one.size() == two.size() && Deployer::sha256File(a) == Deployer::sha256File(b);
}

// Whether any of a game's recorded links is in this folder.
bool hasLinksOf(const QString &gameId, const QJsonObject &record, const QString &folder) {
    const QString staged = childFile(QStringLiteral("/staging"), gameId);
    if (staged.isEmpty())
        return false;
    for (const QJsonValue &v : record.value("deployed").toArray()) {
        const QFileInfo file(folder + "/" + v.toString());
        if (file.isSymLink() && QDir::cleanPath(file.symLinkTarget()).contains(staged + "/"))
            return true;
    }
    return false;
}

// The folder a mod's files go to that is a link out of the game, or "". Writing through it would
// change files that have nothing to do with the game. People do keep their mod folders on another
// drive, so those may lead anywhere.
QString leadsOutside(const QString &gameRoot, const QString &folder) {
    static const QRegularExpression modFolder(
        "^(?:mods|plugins|scripts|nativemods|qmods|melonloader|userlibs|userdata|gdweave(?:/(?:core|mods|configs))?|data(?:/(?:meshes|textures|scripts|interface|sound|music|skse|f4se|sfse))?|ue4ss(?:/mods)?"
        "|bepinex(?:/(?:plugins|patchers|config|core|monomod))?|reframework(?:/plugins)?|red4ext(?:/plugins)?"
        "|archive/pc/mod|r6/(?:scripts|tweaks)|bin/x64/plugins|(?:ship/)?returnofmodding(?:/(?:plugins|plugins_data|config))?"
        "|(?:.+/)?(?:~mods|logicmods)|.+/binaries/win64/(?:mods|ue4ss(?:/mods)?))$",
        QRegularExpression::CaseInsensitiveOption);
    QStringList allowed{QFileInfo(gameRoot).canonicalFilePath()};
    QString path;
    for (const QString &part : folder.split('/', Qt::SkipEmptyParts)) {
        path = path.isEmpty() ? part : path + "/" + part;
        const QFileInfo info(gameRoot + "/" + path);
        if (!info.exists() && !info.isSymLink())
            break; // Modbox will make this one
        const QString real = info.canonicalFilePath();
        if (!real.isEmpty() && std::any_of(allowed.cbegin(), allowed.cend(), [&](const QString &root) { return real == root || real.startsWith(root + "/"); }))
            continue;
        if (real.isEmpty() || !modFolder.match(path).hasMatch())
            return path;
        allowed << real;
    }
    return {};
}

// Whether a file is one of the archive kinds mods come in. bsdtar reads many more, and one of those,
// mtree, is a text file that names files on this PC as its content, which some versions then copy.
bool isRealArchive(const QString &path) {
    // Undoes any compression, so a .tar.gz is judged by what is in it.
    QProcess cat;
    cat.setStandardInputFile(QProcess::nullDevice());
    cat.setStandardErrorFile(QProcess::nullDevice());
    cat.start("bsdcat", {QFileInfo(path).absoluteFilePath()});
    QByteArray head;
    while (head.size() < 512 && (cat.bytesAvailable() > 0 || cat.waitForReadyRead(10000)))
        head += cat.read(512 - head.size());
    cat.kill();
    cat.waitForFinished();
    if (QFile file(path); head.isEmpty() && file.open(QIODevice::ReadOnly))
        head = file.read(512);

    if (head.startsWith("#mtree"))
        return false;
    for (const char *start : {"PK\x03\x04", "PK\x05\x06", "PK00PK\x03\x04", "7z\xBC\xAF\x27\x1C", "Rar!\x1A\x07"}) {
        if (head.startsWith(start))
            return true;
    }
    if (head.size() < 512 || head.mid(257, 5) == "ustar")
        return head.size() == 512;
    // Tars from before that mark only have a sum of their first block.
    uint sum = 8 * ' ';
    for (int i = 0; i < 512; ++i)
        sum += i >= 148 && i < 156 ? 0 : uchar(head[i]);
    bool isNumber = false;
    const uint written = QByteArray(head.mid(148, 8).constData()).trimmed().toUInt(&isNumber, 8);
    return isNumber && written == sum;
}

// Older zip programs write names in the PC's own character set. Qt doesn't list files with such
// names, so they would go missing without a word.
void repairNames(const QByteArray &folder) {
    QByteArrayList names;
    if (DIR *dir = ::opendir(folder.constData())) {
        while (const dirent *entry = ::readdir(dir))
            names << entry->d_name;
        ::closedir(dir);
    }
    struct stat info;
    for (QByteArray name : std::as_const(names)) {
        if (name == "." || name == "..")
            continue;
        if (!QUtf8StringView(name).isValidUtf8()) {
            QByteArray fixed(name.size() * 4, '\0');
            char *in = name.data(), *out = fixed.data();
            size_t inLeft = name.size(), outLeft = fixed.size();
            const iconv_t converter = ::iconv_open("UTF-8", "CP437"); // what the zip format says they are
            const bool converted = converter != iconv_t(-1) && ::iconv(converter, &in, &inLeft, &out, &outLeft) != size_t(-1);
            if (converter != iconv_t(-1))
                ::iconv_close(converter);
            fixed = converted ? fixed.left(fixed.size() - qsizetype(outLeft)) : name.toPercentEncoding(" ()[]+,");
            while (::lstat((folder + "/" + fixed).constData(), &info) == 0)
                fixed.prepend('_');
            if (std::rename((folder + "/" + name).constData(), (folder + "/" + fixed).constData()) == 0)
                name = fixed;
        }
        const QByteArray path = folder + "/" + name;
        if (::lstat(path.constData(), &info) == 0 && S_ISDIR(info.st_mode))
            repairNames(path);
    }
}

// What a file or unpacked folder is when it is no mod, in words for the user, or "".
QString notAMod(const QString &path) {
    const QFileInfo info(path);
    const QString packHint = Deployer::tr("This is a mod pack. Use Import pack under Share & Settings.");
    if (info.isDir())
        return QFileInfo::exists(path + "/modbox-pack.json") || QFileInfo::exists(path + "/export.r2x") ? packHint : QString();

    const QString name = info.fileName().toLower();
    if (name.endsWith(".modbox.zip") || name.endsWith(".modbox.json") || name.endsWith(".r2z"))
        return packHint;
    QFile file(path);
    QByteArray head = file.open(QIODevice::ReadOnly) ? file.read(1024) : QByteArray();
    if (head.startsWith("\xEF\xBB\xBF"))
        head.remove(0, 3);
    head = head.trimmed().toLower();
    if (head.startsWith("<!doctype html") || head.startsWith("<html"))
        return Deployer::tr("%1 is a web page, not a mod. Open the page in your browser, download the mod there and add that file.").arg(info.fileName());
    static const QSet<QString> others = {
        "png", "jpg", "jpeg", "gif", "webp", "bmp", "svg", "ico", "tif", "tiff", "avif", "heic",
        "mp4", "mkv", "webm", "avi", "mov", "wmv", "m4v",
        "pdf", "doc", "docx", "odt", "rtf", "xls", "xlsx", "ods", "ppt", "pptx", "odp", "epub",
        "txt", "md", "log", "nfo", "url", "html", "htm", "mhtml",
    };
    if (others.contains(info.suffix().toLower()))
        return Deployer::tr("%1 isn't a mod. Add the .zip, .7z or .rar file you downloaded, or the folder with the mod in it.").arg(info.fileName());
    return {};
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
        // The same version put in again is still another set of files.
        const QString folder = m.stagingPath.section('/', -1);
        if (folder.contains('~'))
            h.addData(folder.toUtf8());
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
    return childFile(m_dataRoot + "/staging", gameId);
}

QString Deployer::backupRoot(const QString &gameId) const {
    return childFile(m_dataRoot + "/backups", gameId);
}

QString Deployer::deploymentRecordPath(const QString &gameId) const {
    return childFile(m_dataRoot + "/deployments", gameId + ".json");
}

QString Deployer::stateFilePath(const QString &gameId) const {
    return childFile(m_dataRoot + "/state", gameId + ".json");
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
    const bool tooLong = out.toUtf8().size() > kMaxIdBytes;
    if (!out.isEmpty() && !tooLong)
        return out;
    // What is left has to tell this name from others that lose the same characters.
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(raw.toUtf8(), QCryptographicHash::Sha256).toHex().left(10));
    while (out.toUtf8().size() > kMaxIdBytes - 11)
        out.chop(1);
    return (out.isEmpty() ? QStringLiteral("mod") : out) + "-" + hash;
}

Deployer::FileName Deployer::readFileName(const QFileInfo &path) {
    if (path.isDir())
        return readFileName(path.fileName());
    QString stem = path.completeBaseName();
    if (stem.endsWith(".tar", Qt::CaseInsensitive))
        stem.chop(4);
    return readFileName(stem);
}

Deployer::FileName Deployer::readFileName(const QString &stem) {
    // A browser adds " (1)" when the same file is downloaded again.
    static const QRegularExpression again(QStringLiteral("\\s*\\(\\d{1,3}\\)$"));
    // Name-mod-version-time; the version has '-' where it had points.
    static const QRegularExpression nexus(QStringLiteral("^(.*?\\S)-(\\d{1,8})-(v?\\d[0-9A-Za-z]*(?:-[0-9A-Za-z]+)*?)-(\\d{10})$"));
    static const QRegularExpression versioned(
        QStringLiteral("^(.*?[A-Za-z].*?)[-_ .]+(?:v(\\d+(?:[._]\\d+)*[a-z]?)|(\\d+(?:[._]\\d+)+[a-z]?))"
                       "((?:[-_ .]+(?:windows|win64|win|x64|linux|installer|release|final|main|full))*)$"),
        QRegularExpression::CaseInsensitiveOption);
    // Names short enough that nobody would know them.
    static const QHash<QString, QString> spelledOut = {{"cet", "Cyber Engine Tweaks"}, {"red4ext", "RED4ext"}, {"smapi", "SMAPI"},
                                                       {"bg3se", "BG3 Script Extender"}, {"ue4ss", "UE4SS"}, {"nvse", "xNVSE"},
                                                       {"f4se", "F4SE"}, {"skse64", "SKSE64"}, {"obse", "xOBSE"}, {"fose", "FOSE"}, {"sfse", "SFSE"}};
    FileName out;
    QString rest = stem;
    rest.remove(again);
    if (const auto m = nexus.match(rest); m.hasMatch()) {
        out.key = m.captured(1);
        out.nexusModId = m.captured(2);
        out.version = m.captured(3).replace('-', '.');
        if (out.version.startsWith('v', Qt::CaseInsensitive))
            out.version.remove(0, 1);
    } else if (const auto v = versioned.match(rest); v.hasMatch()) {
        out.key = v.captured(1);
        out.version = (v.hasCaptured(2) ? v.captured(2) : v.captured(3)).replace('_', '.');
    } else {
        out.key = rest;
    }
    out.key = out.key.trimmed();
    if (out.key.isEmpty())
        out.key = stem;
    out.name = out.key;
    if (!out.name.contains(' ') && out.name.count('_') >= 1)
        out.name.replace('_', ' ');
    out.name = spelledOut.value(out.name.toLower(), out.name);
    return out;
}

QString Deployer::plainText(const QString &text, int maxLength) {
    static const QRegularExpression markup("\\x1b\\[[0-9;?]*[ -/]*[@-~]|\\x1b\\][^\\x07\\x1b]*(?:\\x07|\\x1b\\\\)|<[^<>]*>");
    QString out;
    for (const char32_t c : text.left(64 * 1024).remove(markup).toUcs4()) {
        if (c != '<' && c != '>')
            out += QChar::isPrint(c) ? QString::fromUcs4(&c, 1) : QStringLiteral(" ");
    }
    out = out.simplified();
    if (out.size() > maxLength)
        out.truncate(out[maxLength].isLowSurrogate() ? maxLength - 1 : maxLength);
    return out.trimmed();
}

bool Deployer::isSettingsFile(const QString &path) {
    static const QSet<QString> known = {"cfg", "ini", "toml", "json", "yml", "yaml", "xml", "txt", "conf", "properties", "csv"};
    return known.contains(QFileInfo(path).suffix().toLower());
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

Deployer::Unpacked Deployer::unpack(const QString &archivePath, const QString &destDir) {
    QDir().mkpath(destDir);
    if (!isRealArchive(archivePath))
        return Unpacked::Damaged;
    const quint64 limit = kUnpackAllowance + kMaxRatio * QFileInfo(archivePath).size();
    const auto measure = [&] {
        // Not with QDir, which leaves out names that aren't valid UTF-8.
        namespace fs = std::filesystem;
        std::error_code failed;
        quint64 bytes = 0, entries = 0;
        for (fs::recursive_directory_iterator it(destDir.toStdString(), fs::directory_options::skip_permission_denied, failed), end;
             !failed && it != end; it.increment(failed)) {
            std::error_code gone;
            if (!it->is_symlink(gone) && it->is_regular_file(gone)) {
                const quint64 size = it->file_size(gone);
                bytes += gone ? 0 : size;
            }
            if (++entries > kMaxEntries || bytes > limit)
                return Unpacked::TooBig;
        }
        // A small mod still fits on a disk that is nearly full.
        return bytes > kUnpackAllowance && QStorageInfo(destDir).bytesAvailable() < kKeepFree ? Unpacked::DiskFull : Unpacked::Yes;
    };
    const auto run = [&](const QString &program, const QStringList &args) {
        if (QStandardPaths::findExecutable(program).isEmpty())
            return Unpacked::Damaged;
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("LC_ALL", "C.UTF-8"); // File names are UTF-8 whatever the session's language
        proc.setProcessEnvironment(env);
        // Nobody is there to answer a question about a password or a full disk.
        proc.setStandardInputFile(QProcess::nullDevice());
        proc.setStandardOutputFile(QProcess::nullDevice());
        proc.start(program, args);
        if (!proc.waitForStarted(5000))
            return Unpacked::Damaged;
        QElapsedTimer total;
        total.start();
        Unpacked verdict = Unpacked::Yes;
        int pause = 100;
        while (!proc.waitForFinished(pause) && proc.state() != QProcess::NotRunning) {
            QElapsedTimer look;
            look.start();
            verdict = measure();
            pause = int(std::clamp<qint64>(10 * look.elapsed(), 100, 2000));
            if (verdict == Unpacked::Yes && total.elapsed() > kUnpackTimeoutMs)
                verdict = Unpacked::Damaged;
            if (verdict != Unpacked::Yes) {
                proc.kill();
                proc.waitForFinished();
                break;
            }
        }
        // Folders may come out unreadable, which would hide their size and protect links in them.
        QProcess::execute("chmod", {"-R", "u+rwX", destDir});
        if (verdict == Unpacked::Yes)
            verdict = measure();
        if (verdict != Unpacked::Yes || (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0))
            return verdict;
        const QByteArray complaint = proc.readAllStandardError().toLower();
        for (const char *full : {"no space left", "not enough space", "disk full", "quota exceeded"}) {
            if (complaint.contains(full))
                return Unpacked::DiskFull;
        }
        return Unpacked::Damaged;
    };

    const QString lower = archivePath.toLower();
    const bool sevenZipFirst = lower.endsWith(".7z") || lower.endsWith(".rar");
    const auto bsdtar = [&] { return run("bsdtar", {"-xf", archivePath, "-C", destDir}); };
    Unpacked result = sevenZipFirst ? run("7z", {"x", "-y", "-o" + destDir, archivePath}) : bsdtar();
    if (result == Unpacked::Damaged) {
        // Start over, so what the first tool left can't mix with what the second one finds.
        QDir(destDir).removeRecursively();
        QDir().mkpath(destDir);
        result = sevenZipFirst ? bsdtar() : run("unzip", {"-o", "-q", archivePath, "-d", destDir});
    }
    if (result != Unpacked::Yes)
        return result;
    repairNames(QFile::encodeName(destDir));

    // Mods are plain files. A link in an archive could read or overwrite the user's own files once
    // it sits in the game folder, so none survive, hidden ones included.
    QStringList unwanted;
    bool hasFiles = false;
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString entry = it.next();
        const QFileInfo fi(entry);
        if (fi.isSymLink() || (!fi.isDir() && !fi.isFile()))
            unwanted << entry;
        else
            hasFiles = hasFiles || fi.isFile();
    }
    for (const QString &entry : std::as_const(unwanted)) {
        if (!QFile::remove(entry))
            return Unpacked::Damaged;
    }
    if (!splitWindowsPaths(destDir))
        return Unpacked::Damaged;
    return hasFiles ? Unpacked::Yes : Unpacked::Damaged;
}

bool Deployer::extractArchive(const QString &archivePath, const QString &destDir, QString *error) {
    const QString name = QFileInfo(archivePath).fileName();
    QString message;
    switch (unpack(archivePath, destDir)) {
    case Unpacked::Yes:
        return true;
    case Unpacked::TooBig:
        message = tr("%1 unpacks to far more than it should, so Modbox stopped.").arg(name);
        break;
    case Unpacked::DiskFull:
        message = tr("There isn't enough free space on the disk to unpack %1.").arg(name);
        break;
    case Unpacked::Damaged:
        message = tr("%1 is damaged or isn't a mod archive. Download it again.").arg(name);
        break;
    }
    if (error)
        *error = message;
    return false;
}

QString Deployer::toStored(const QString &path) const {
    return path.startsWith(m_dataRoot + "/") ? path.mid(m_dataRoot.size() + 1) : path;
}

QString Deployer::fromStored(const QString &gameId, const QString &path) const {
    if (path.isEmpty() || path.startsWith(m_dataRoot + "/"))
        return path;
    if (QDir::isRelativePath(path))
        return m_dataRoot + "/" + path;
    // Written before Modbox's folder moved, so look for the same one here.
    const QString staged = stagingRoot(gameId);
    if (staged.isEmpty())
        return path;
    const QString marker = QStringLiteral("/staging/%1/").arg(QFileInfo(staged).fileName());
    const qsizetype at = path.lastIndexOf(marker);
    const QString here = at < 0 ? QString() : staged + "/" + path.mid(at + marker.size());
    return !here.isEmpty() && QFileInfo::exists(here) ? here : path;
}

GameModState Deployer::loadState(const QString &gameId) const {
    GameModState state;
    state.gameId = gameId;

    QFile file(stateFilePath(gameId));
    if (file.open(QIODevice::ReadOnly)) {
        QJsonObject stored = QJsonDocument::fromJson(file.readAll()).object();
        if (stored.isEmpty())
            stored = readJsonObject(stateCopyPath(gameId)); // Damaged, by a power cut or a full disk
        state = GameModState::fromJson(stored);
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

    for (ProfileEntry &p : state.profiles) {
        for (ModEntry &m : p.mods)
            m.stagingPath = fromStored(gameId, m.stagingPath);
        recomputeConflicts(&p);
    }

    return state;
}

QString Deployer::stateCopyPath(const QString &gameId) const {
    const QString path = stateFilePath(gameId);
    return path.isEmpty() ? QString() : path + ".copy";
}

bool Deployer::canReadState(const QString &gameId, QString *error) const {
    const QString path = stateFilePath(gameId);
    if (!QFileInfo::exists(path) || !readJsonObject(path).isEmpty() || !readJsonObject(stateCopyPath(gameId)).isEmpty())
        return true;
    if (error)
        *error = tr("The list of this game's packs is damaged, so Modbox changes nothing: %1. Put that file back from a backup, or delete it to start over.").arg(path);
    return false;
}

bool Deployer::saveState(const GameModState &state, QString *error) const {
    // An empty list must never take the place of one that only couldn't be read.
    if (!canReadState(state.gameId, error))
        return false;
    // Paths are kept relative, so Modbox's folder can be moved or restored from a backup.
    GameModState stored = state;
    for (ProfileEntry &p : stored.profiles) {
        for (ModEntry &m : p.mods)
            m.stagingPath = toStored(m.stagingPath);
    }
    const QJsonObject json = stored.toJson();
    if (!writeJson(stateFilePath(state.gameId), json, error))
        return false;
    writeJson(stateCopyPath(state.gameId), json, nullptr);
    return true;
}

bool Deployer::updateState(const QString &gameId, const std::function<bool(GameModState &)> &change, QString *error) const {
    const GameLock lock(*this, gameId);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(gameId);
    return change(state) && saveState(state, error);
}

ProfileEntry *Deployer::profileToChange(GameModState &state, const QString &name, QString *error) {
    ProfileEntry *profile = state.findProfile(name);
    if (!profile && error)
        *error = tr("There is no pack called %1.").arg(name);
    return profile;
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
    const GameLock lock(*this, gameId, kInstallWaitMs);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(gameId);
    ProfileEntry created;
    created.name = name.trimmed();
    if (!isFreeName(state, created.name, error))
        return false;

    QStringList copied;
    const auto giveUp = [&] {
        for (const QString &folder : std::as_const(copied))
            QDir(folder).removeRecursively();
        return false;
    };
    if (const ProfileEntry *source = cloneFrom.isEmpty() ? nullptr : state.findProfile(cloneFrom)) {
        created.mods = source->mods;
        created.dllOverrides = source->dllOverrides;
        // Each pack has its own files, so settings changed in one don't show up in the other.
        for (ModEntry &m : created.mods) {
            if (!QDir(m.stagingPath).exists())
                continue; // deployProfile() says so when it is needed
            const QString folder = newStagingFolder(gameId, m.id, m.version);
            if (folder.isEmpty() || !copyStaged(m.stagingPath, folder)) {
                if (error)
                    *error = tr("Couldn't copy the files of %1. Check the free space on your disk.").arg(m.name);
                return giveUp();
            }
            copied << folder;
            m.stagingPath = folder;
        }
    }
    state.profiles.append(created);
    state.activeProfile = created.name;
    return saveState(state, error) || giveUp();
}

bool Deployer::renameProfile(const QString &gameId, const QString &from, const QString &to, QString *error) const {
    const GameLock lock(*this, gameId);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(gameId);
    ProfileEntry *profile = profileToChange(state, from, error);
    if (!profile)
        return false;
    const QString old = profile->name, name = to.trimmed();
    if (isBuiltIn(old)) {
        if (error)
            *error = tr("Modded and Original can't be renamed.");
        return false;
    }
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
    QJsonObject record = readJsonObject(deploymentRecordPath(gameId));
    if (record.value("profile").toString().compare(old, Qt::CaseInsensitive) == 0) {
        record.insert("profile", name);
        writeJson(deploymentRecordPath(gameId), record, nullptr);
    }
    return true;
}

bool Deployer::deleteProfile(const QString &gameId, const QString &name, QString *error) const {
    const GameLock lock(*this, gameId);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(gameId);
    const ProfileEntry *profile = profileToChange(state, name, error);
    if (!profile)
        return false;
    if (isBuiltIn(profile->name)) {
        if (error)
            *error = tr("Modded and Original can't be deleted.");
        return false;
    }
    QStringList staged;
    for (const ModEntry &m : profile->mods)
        staged << m.stagingPath;
    state.profiles.removeIf([&](const ProfileEntry &p) { return p.name.compare(name, Qt::CaseInsensitive) == 0; });
    if (state.activeProfile.compare(name, Qt::CaseInsensitive) == 0)
        state.activeProfile = QStringLiteral("Default");
    if (!saveState(state, error))
        return false;
    releaseStaging(gameId, staged);
    return true;
}

bool Deployer::setActiveProfile(const QString &gameId, const QString &name, QString *error) const {
    return updateState(gameId, [&](GameModState &state) {
        const ProfileEntry *p = profileToChange(state, name, error);
        if (!p)
            return false;
        if (const ProfileEntry *previous = state.findProfile(state.activeProfile); p->isVanilla && previous && !previous->isVanilla)
            state.lastModdedProfile = previous->name;
        state.activeProfile = p->name;
        return true;
    }, error);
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

    // FromSoftware games start through me3, which reads each mod where Modbox keeps it: nothing goes
    // into the game, and Steam's Play stays the game as it came, online and with its anti-cheat.
    if (game.loaderType == "ME3") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("me3");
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

    // BepInEx's own release zip, for Windows and for Linux games: it has to sit next to the game's
    // program to load at all.
    if ((stagedHas("winhttp.dll") && stagedHas("doorstop_config.ini")) || (stagedHas("libdoorstop.so") && stagedHas("run_bepinex.sh"))) {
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

    // Return of Modding (Hades II, Risk of Rain Returns): its DLL next to the game's program, each mod in a
    // folder named Team-Name under ReturnOfModding/plugins, and its data and settings in folders of that
    // name under plugins_data and config.
    const bool isRomLoader = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
        return f.startsWith("ReturnOfModdingPack/", Qt::CaseInsensitive);
    });
    if (game.loaderType == "ReturnOfModding" || isRomLoader) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("returnofmodding");
        // Hades II keeps its program in Ship/.
        const QString root = !game.installPath.isEmpty() && QDir(game.installPath).entryList({"*.exe"}, QDir::Files).isEmpty()
                                     && QFileInfo(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, "Ship")).isDir()
                                 ? resolveCaseInsensitivePath(game.installPath, "Ship") + "/"
                                 : QString();
        if (isRomLoader) {
            for (const QString &f : stagedFiles) {
                if (f.startsWith("ReturnOfModdingPack/", Qt::CaseInsensitive))
                    map.insert(f, root + f.mid(20));
            }
            return map;
        }
        // A download with the mod in a folder of its own.
        QString around = stagedFiles.isEmpty() ? QString() : stagedFiles.first().section('/', 0, 0) + "/";
        if (around.size() < 2 || std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [&](const QString &f) { return !f.startsWith(around); })
            || !std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [&](const QString &f) {
                   return f.compare(around + "main.lua", Qt::CaseInsensitive) == 0 || f.compare(around + "manifest.json", Qt::CaseInsensitive) == 0;
               }))
            around.clear();
        for (const QString &staged : stagedFiles) {
            const QString f = staged.mid(around.size());
            const QString top = f.section('/', 0, 0).toLower();
            if (f.contains('/') && (top == "plugins_data" || top == "config" || top == "plugins"))
                map.insert(staged, root + "ReturnOfModding/" + top + "/" + modId + f.mid(top.size()));
            else
                map.insert(staged, root + "ReturnOfModding/plugins/" + modId + "/" + f); // Its manifest.json too: the loader reads it
        }
        return map;
    }

    // GDWeave itself (winmm.dll + GDWeave/core/...) goes straight to game root.
    const bool hasGDWeaveFiles = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
        return f.startsWith("GDWeave/", Qt::CaseInsensitive);
    });
    if (hasGDWeaveFiles && stagedHas("winmm.dll")) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("gdweave");
        for (const QString &f : stagedFiles) {
            if (!isMetadataBoilerplateFile(f))
                map.insert(f, f);
        }
        return map;
    }

    // GDWeave mods (Webfishing & Godot games): GDWeave/mods/<ModFolder>/...
    if (game.loaderType == "GDWeave"
        || std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) { return f.startsWith("GDWeave/mods/", Qt::CaseInsensitive); })) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("gdweave");
        const bool hasLooseModFiles = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
            return !f.contains('/') && (f.endsWith(".pck", Qt::CaseInsensitive) || f.endsWith(".dll", Qt::CaseInsensitive));
        });
        QSet<QString> modFolders; // Mods zipped in a folder of their own keep it
        for (const QString &f : stagedFiles) {
            if (f.count('/') == 1 && f.endsWith("/manifest.json", Qt::CaseInsensitive))
                modFolders.insert(f.section('/', 0, 0));
        }
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f) && !(hasLooseModFiles && f.compare("manifest.json", Qt::CaseInsensitive) == 0))
                continue;
            if (f.startsWith("GDWeave/", Qt::CaseInsensitive))
                map.insert(f, f);
            else if (f.startsWith("mods/", Qt::CaseInsensitive))
                map.insert(f, "GDWeave/" + f);
            else if (modFolders.contains(f.section('/', 0, 0)))
                map.insert(f, "GDWeave/mods/" + f);
            else
                map.insert(f, "GDWeave/mods/" + modId + "/" + f);
        }
        return map;
    }

    if (game.loaderType == "SMAPI") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("smapi");
        return placeStardewFiles(stagedFiles, smapiModsIn(stagingDir), modId);
    }

    // Bethesda Creation Engine (Skyrim SE, Fallout 4, New Vegas, Oblivion, Starfield):
    // route loose Data assets & plugins (.esp/.esm/.esl/.bsa/.ba2) into Data/, while script extenders stay at root.
    if (game.loaderType == "CreationEngine") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("creation_engine");
        auto isScriptExtenderRootFile = [](const QString &f) {
            static const QRegularExpression extender("^(?:skse|f4se|nvse|obse|fose|sfse).*\\.(?:dll|exe|txt)$");
            const QString lower = f.toLower();
            return !f.contains('/') && (extender.match(lower).hasMatch()
                   || lower == "bink2w64.dll" || lower.startsWith("d3dx9_") || lower == "d3d11.dll" || lower == "dxgi.dll");
        };
        const bool hasRootPlugin = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
            return !f.contains('/') && isDataFile(f.toLower());
        });
        // The script extenders come with their own source code, which the game has no use for.
        const bool isExtender = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) {
            return !f.contains('/') && f.endsWith("_loader.exe", Qt::CaseInsensitive);
        });
        auto isDataAsset = [&](const QString &f) {
            const QString lower = f.toLower();
            if (isDataFile(lower))
                return true;
            if (hasRootPlugin && !f.contains('/') && lower.endsWith(".ini") && !isScriptExtenderRootFile(f))
                return true;
            return f.contains('/') && isDataFolder(lower.section('/', 0, 0));
        };
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f) || f.startsWith("fomod/", Qt::CaseInsensitive)
                || (isExtender && f.startsWith("src/", Qt::CaseInsensitive)))
                continue;
            if (f.startsWith("Data/", Qt::CaseInsensitive))
                map.insert(f, "Data/" + f.mid(5));
            else if (isScriptExtenderRootFile(f))
                map.insert(f, f);
            else if (isDataAsset(f))
                map.insert(f, "Data/" + f);
            else
                map.insert(f, f);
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

    // A mod laid out like the game itself, such as Pal/Content/Paks/LogicMods/X.pak with
    // Pal/Binaries/Win64/Mods/X/Scripts/main.lua: every file goes where it says. Its UE4SS part goes
    // into ue4ss/Mods, where UE4SS 3 and newer look, unless an older UE4SS sits beside the game's program.
    if (!unrealWin64.isEmpty() && !unrealPaks.isEmpty()) {
        const QString project = unrealPaks.left(unrealPaks.size() - QStringLiteral("/Content/Paks").size());
        auto inGame = [&](const QString &f) -> QString {
            if (f.startsWith(project + "/", Qt::CaseInsensitive))
                return f.mid(project.size() + 1);
            if (f.startsWith("Content/Paks/", Qt::CaseInsensitive) || f.startsWith("Binaries/Win64/", Qt::CaseInsensitive))
                return f;
            return {};
        };
        const bool gameLayout = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [&](const QString &f) {
            const QString rel = inGame(f);
            return rel.startsWith("Content/", Qt::CaseInsensitive) || rel.startsWith("Binaries/", Qt::CaseInsensitive);
        });
        if (gameLayout) {
            const QFileInfo oldUe4ss(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, unrealWin64 + "/UE4SS.dll"));
            const bool besideProgram = oldUe4ss.isFile() && !oldUe4ss.isSymLink()
                                       && !QFileInfo(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, unrealWin64 + "/ue4ss")).isDir();
            bool scripts = false;
            for (const QString &f : stagedFiles) {
                const QString rel = inGame(f);
                if (rel.isEmpty() || isMetadataBoilerplateFile(f))
                    continue;
                if (rel.startsWith("Binaries/Win64/Mods/", Qt::CaseInsensitive)) {
                    scripts = true;
                    map.insert(f, unrealWin64 + (besideProgram ? "/Mods/" : "/ue4ss/Mods/") + rel.mid(20));
                } else if (rel.startsWith("Binaries/Win64/", Qt::CaseInsensitive)) {
                    map.insert(f, unrealWin64 + "/" + rel.mid(15));
                } else {
                    map.insert(f, project + "/" + rel);
                }
            }
            if (detectedKindOut)
                *detectedKindOut = scripts ? QStringLiteral("ue4ss") : QStringLiteral("unreal_pak");
            return map;
        }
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
        // Files that take the place of the game's own, such as in PlateUp_Data, go where those are.
        const auto ofTheGame = [&](const QString &f) {
            if (game.installPath.isEmpty())
                return false;
            const QString top = f.section('/', 0, 0);
            const QFileInfo there(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, top));
            if (!f.contains('/'))
                return there.isFile() && !there.isSymLink();
            return there.isDir() && !there.isSymLink() && top.compare("BepInEx", Qt::CaseInsensitive) != 0
                   && (top.endsWith("_Data", Qt::CaseInsensitive) || top.compare("MonoBleedingEdge", Qt::CaseInsensitive) == 0);
        };
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const QString lower = f.toLower();
            if (lower.startsWith("bepinex/") || ofTheGame(f)) {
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

    // What isn't a .pak replaces the game's files. The .pak files go to a folder outside the game, see planBg3().
    if (game.loaderType == "BG3") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bg3");
        static const QSet<QString> inData = {"generated", "public", "mods", "localization", "video"};
        for (const QString &f : stagedFiles) {
            const QString lower = f.toLower(), top = lower.section('/', 0, 0);
            if (lower.endsWith(".pak"))
                continue;
            if (!f.contains('/')) {
                // The Script Extender and the Native Mod Loader come without their folder.
                if (lower.endsWith(".dll") || lower.startsWith("scriptextender"))
                    map.insert(f, "bin/" + f);
            } else if (top == "bin" || top == "data") {
                map.insert(f, f);
            } else if (top == "nativemods") {
                map.insert(f, "bin/" + f);
            } else if (inData.contains(top)) {
                map.insert(f, "Data/" + f);
            }
        }
        return map;
    }

    if (game.loaderType == "REDengine" && isCyberpunk(game)) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("cyberpunk");
        const bool knowsItsPlace = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [](const QString &f) { return !cyberpunkPlace(f).isEmpty(); });
        // A mod for REDmod is <name>/info.json with archives/, scripts/, tweaks/ or customSounds/ next to
        // it, in a folder called mods or not. The game reads that folder only through its free REDmod
        // DLC; archives alone work from archive/pc/mod as well.
        QMap<QString, bool> redmods; // its folder, and whether it has more than archives
        for (const QString &f : stagedFiles) {
            if (f.endsWith("/info.json", Qt::CaseInsensitive) && f.count('/') == (f.startsWith("mods/", Qt::CaseInsensitive) ? 2 : 1))
                redmods.insert(f.chopped(9), false);
        }
        const auto isArchive = [](const QString &f) { return f.endsWith(".archive", Qt::CaseInsensitive) || f.endsWith(".xl", Qt::CaseInsensitive); };
        const auto redmodOf = [&](const QString &f) {
            auto it = redmods.begin();
            while (it != redmods.end() && !f.startsWith(it.key(), Qt::CaseInsensitive))
                ++it;
            return it;
        };
        for (const QString &f : stagedFiles) {
            const auto it = redmodOf(f);
            if (it == redmods.end())
                continue;
            const QString rest = f.mid(it.key().size());
            if (rest.compare("info.json", Qt::CaseInsensitive) != 0 && !isMetadataBoilerplateFile(rest) && !(rest.startsWith("archives/", Qt::CaseInsensitive) && isArchive(rest)))
                it.value() = true;
        }
        for (const QString &f : stagedFiles) {
            if (const auto it = redmodOf(f); it != redmods.end()) {
                const QString rest = f.mid(it.key().size());
                if (it.value())
                    map.insert(f, "mods/" + it.key().section('/', -2, -2) + "/" + rest);
                else if (isArchive(rest))
                    map.insert(f, "archive/pc/mod/" + f.section('/', -1));
                continue;
            }
            const QString place = cyberpunkPlace(f);
            if (!place.isEmpty())
                map.insert(f, place);
            else if (!knowsItsPlace && !isMetadataBoilerplateFile(f)) // With it, the rest is pictures and instructions
                map.insert(f, f);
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

QString Deployer::partsKind(const GameEntry &game) {
    if (game.loaderType == "CreationEngine" || game.loaderType == "BG3")
        return game.loaderType;
    return game.loaderType == "REDengine" && isCyberpunk(game) ? QStringLiteral("Cyberpunk") : QString();
}

bool Deployer::installFromPath(const GameEntry &game,
                               const QString &profileName,
                               const QString &localPath,
                               const ModEntry &metadataHint,
                               ModEntry *installedOut,
                               QString *error) const {
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    const QFileInfo srcInfo(localPath);
    if (!srcInfo.exists())
        return fail(tr("Can't find %1.").arg(localPath));
    // Every way to add a mod ends up here: the store, links, packs, dropped files and the command line.
    if (game.modsBlocked)
        return fail(antiCheatRefusal(game));
    if (const QString problem = notAMod(localPath); !problem.isEmpty())
        return fail(problem);

    const auto canTakeMods = [&](const ProfileEntry *profile) {
        if (profile && profile->isVanilla && error)
            *error = tr("Original is the game without mods. Pick another pack first.");
        return profile && !profile->isVanilla;
    };
    {
        GameModState state = loadState(game.id);
        if (!canTakeMods(profileToChange(state, profileName, error)))
            return false;
    }

    const FileName fromName = readFileName(srcInfo);
    const QString baseName = metadataHint.name.isEmpty() ? fromName.name : metadataHint.name;
    // Without the version, so that the next version of a file replaces this one.
    QString modId = sanitizeModId(!metadataHint.id.isEmpty() ? metadataHint.id : metadataHint.name.isEmpty() ? fromName.id() : baseName);

    // Unpack to one side first: a broken download can't damage a copy that works, and other
    // changes to the game don't have to wait for it.
    QDir().mkpath(m_dataRoot + "/staging");
    for (const QFileInfo &old : QDir(m_dataRoot + "/staging").entryInfoList({".incoming-*", ".fomod-*"}, QDir::Dirs | QDir::Hidden)) {
        if (old.lastModified().daysTo(QDateTime::currentDateTime()) > 1)
            QDir(old.absoluteFilePath()).removeRecursively(); // from an install that was cut short
    }
    QTemporaryDir incoming(m_dataRoot + "/staging/.incoming-XXXXXX");
    const QString unpacked = incoming.filePath("mod");
    if (!incoming.isValid() || !QDir().mkpath(unpacked))
        return fail(tr("Couldn't save the mod's files in %1.").arg(m_dataRoot + "/staging"));

    QString hash;
    ModEntry mod = metadataHint;
    if (srcInfo.isDir()) {
        if (!copyDirRecursive(localPath, unpacked, error))
            return false;
        unwrap(unpacked, game);
    } else if (isArchivePath(localPath)) {
        hash = sha256File(localPath);
        if (!extractArchive(localPath, unpacked, error))
            return false;
        const QString smapi = game.loaderType == "SMAPI" ? smapiPayload(unpacked) : QString();
        if (!smapi.isEmpty() && !isLinuxStardew(game.installPath))
            return fail(tr("This is the Windows version of %1. Switch it to the Linux version: in Steam, open the game's Properties and turn off the compatibility tool.").arg(game.title));
        if (!smapi.isEmpty()) {
            // SMAPI's installer. What it would put in the game goes into the pack instead, so it can be taken out again.
            const QString payload = incoming.filePath("smapi");
            if (!QFile::rename(smapi, smapi + ".zip") || !QDir().mkpath(payload) || !extractArchive(smapi + ".zip", payload, error))
                return false;
            const auto version = QRegularExpression("\\d+(?:\\.\\d+)+").match(QFileInfo(smapi).path().section('/', -3, -3));
            if (!prepareSmapi(payload) || !QDir(unpacked).removeRecursively() || !QDir().rename(payload, unpacked))
                return fail(tr("This version of SMAPI is packed in a way that Modbox doesn't know."));
            modId = QStringLiteral("Pathoschild-SMAPI"); // The next version takes its place
            mod.name = QStringLiteral("SMAPI");
            mod.author = QStringLiteral("Pathoschild");
            mod.version = version.hasMatch() ? version.captured(0) : metadataHint.version;
        } else if (const QString problem = notAMod(unpacked); !problem.isEmpty()) {
            return fail(problem);
        }
        unwrap(unpacked, game);
    } else {
        hash = sha256File(localPath);
        if (!pathStaysInside(srcInfo.absolutePath(), localPath))
            return fail(tr("Couldn't copy %1.").arg(srcInfo.fileName()));
        if (!QFile::copy(localPath, unpacked + "/" + srcInfo.fileName()))
            return fail(tr("Couldn't copy %1.").arg(srcInfo.fileName()));
    }
    // If the archive or directory is a FOMOD installer (non-interactive path such as CLI or pack import),
    // assemble it with the choices made before, or else the installer's own, so fomod/ and conflicting
    // option folders never land in the game.
    QJsonObject choices;
    FomodConfig fomodCfg;
    const bool hasInstaller = !FomodInstaller::findModuleConfig(unpacked).isEmpty();
    if (hasInstaller && !FomodInstaller::parse(unpacked, &fomodCfg, error))
        return false;
    if (hasInstaller || FomodInstaller::partsOf(unpacked, partsKind(game), &fomodCfg)) {
        const QString assembled = incoming.filePath("assembled");
        fomodCfg.fileState = fileStates(game, profileName, modId);
        const GameModState state = loadState(game.id);
        if (const ProfileEntry *profile = state.findProfile(profileName)) {
            for (const ModEntry &before : profile->mods) {
                if (before.id == modId)
                    choices = FomodInstaller::savedChoices(before.stagingPath);
            }
        }
        const auto selections = FomodInstaller::applySavedChoices(fomodCfg, choices);
        choices = FomodInstaller::serializeChoices(fomodCfg, selections);
        if (!FomodInstaller::assemble(fomodCfg, selections, assembled, error))
            return false;
        QDir(unpacked).removeRecursively();
        if (!QDir().rename(assembled, unpacked))
            return fail(tr("Couldn't prepare the mod's files."));
        unwrap(unpacked, game);
    }

    // BepInEx's start script for Linux games, for people who start the game from Steam.
    if (const QString script = unpacked + "/run_bepinex.sh"; QFileInfo(script).isFile())
        QFile::setPermissions(script, QFile::permissions(script) | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther);

    // Parse Thunderstore manifest.json inside the archive if present.
    mod.id = modId;
    if (mod.name.isEmpty())
        mod.name = baseName;
    if (mod.source.isEmpty())
        mod.source = QStringLiteral("local");
    if (!hash.isEmpty())
        mod.sha256 = hash;

    QFile tsManifest(unpacked + "/manifest.json");
    if (tsManifest.open(QIODevice::ReadOnly)) {
        const QJsonObject mObj = QJsonDocument::fromJson(tsManifest.read(kMaxSettingBytes)).object();
        if (mod.name == baseName && !mObj.value("name").toString().isEmpty())
            mod.name = mObj.value("name").toString();
        if (mod.version.isEmpty() && !mObj.value("version_number").toString().isEmpty())
            mod.version = mObj.value("version_number").toString();
        if (mod.description.isEmpty())
            mod.description = mObj.value("description").toString();
        if (mod.dependencies.isEmpty())
            mod.dependencies = strings(mObj.value("dependencies")).mid(0, 500);
    }
    tsManifest.close();

    if (game.loaderType == "SMAPI") {
        const QList<SmapiMod> inside = smapiModsIn(unpacked);
        if (inside.size() == 1) {
            const SmapiMod &only = inside.first();
            if (mod.name == baseName && !only.name.isEmpty())
                mod.name = only.name;
            if (mod.version.isEmpty() && !only.version.isEmpty())
                mod.version = only.version;
            mod.author = mod.author.isEmpty() ? only.author : mod.author;
            mod.description = mod.description.isEmpty() ? only.description : mod.description;
        }
        mod.provides.clear();
        mod.dependencies.clear();
        for (const SmapiMod &one : inside)
            mod.provides << plainText(one.id, 200);
        for (const SmapiMod &one : inside) {
            for (const QString &id : one.needs) {
                if (!mod.provides.contains(id, Qt::CaseInsensitive) && !mod.dependencies.contains(id, Qt::CaseInsensitive))
                    mod.dependencies << id;
            }
        }
    }

    if (mod.version.isEmpty())
        mod.version = fromName.version;

    // All of this is shown on screen, and whoever made the archive wrote it.
    mod.name = plainText(mod.name, 100);
    if (mod.name.isEmpty())
        mod.name = modId;
    mod.version = plainText(mod.version, 40);
    if (mod.version.isEmpty())
        mod.version = QStringLiteral("1.0.0");
    mod.author = plainText(mod.author, 100);
    mod.description = plainText(mod.description, 500);
    for (QString &dependency : mod.dependencies)
        dependency = plainText(dependency, 200);

    const GameLock lock(*this, game.id, kInstallWaitMs);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(game.id);
    ProfileEntry *profile = profileToChange(state, profileName, error);
    if (!canTakeMods(profile))
        return false;
    QString replacing; // under another id
    if (metadataHint.source.isEmpty() || metadataHint.source == "local") {
        // Before 0.5.0 the version was part of the id: "red4ext-1.32.1". The next version still replaces it.
        for (const ModEntry &m : std::as_const(profile->mods)) {
            if (m.id != mod.id && m.source == "local" && readFileName(m.id).id() == mod.id) {
                mod.id = m.id;
                break;
            }
        }
    }
    if (game.loaderType == "SMAPI" && std::none_of(profile->mods.cbegin(), profile->mods.cend(), [&](const ModEntry &m) { return m.id == mod.id; })) {
        // SMAPI knows a mod by its UniqueID, wherever it came from. Two of one would both be left out,
        // and both go into the same folder of the game.
        for (const ModEntry &m : std::as_const(profile->mods)) {
            const bool same = std::any_of(m.provides.cbegin(), m.provides.cend(), [&](const QString &id) { return mod.provides.contains(id, Qt::CaseInsensitive); });
            if (same) {
                // The id of a mod from Nexus or Thunderstore says where to look for its updates.
                (metadataHint.id.isEmpty() ? mod.id : replacing) = m.id;
                break;
            }
        }
    }

    // Always a folder of its own: the same version may be in use by another pack or be in the game
    // right now, and neither may change because of this one.
    mod.stagingPath = newStagingFolder(game.id, modId, mod.version);
    if (mod.stagingPath.isEmpty() || !QDir().mkpath(stagingRoot(game.id)))
        return fail(tr("Couldn't save the mod's files in %1.").arg(m_dataRoot + "/staging"));
    if (!QDir().rename(unpacked, mod.stagingPath))
        return fail(tr("Couldn't save the mod's files in %1.").arg(mod.stagingPath));

    // Update existing mod entry if reinstalling/upgrading, otherwise append at highest priority.
    const auto existing = std::find_if(profile->mods.begin(), profile->mods.end(), [&](const ModEntry &m) { return m.id == mod.id || m.id == replacing; });
    int maxPrio = 0;
    for (const ModEntry &m : std::as_const(profile->mods))
        maxPrio = std::max(maxPrio, m.priority);
    QString previousStaging;
    // Steam starts these games through a launcher of their own. In its place the script extender's loader
    // starts the game with the mods that need it, from Steam's Play too, and undo brings the launcher back.
    if (const ScriptExtender *extender = scriptExtenderFor(game); extender && !extender->launcher.isEmpty()) {
        const QString loader = mod.stagingPath + "/" + resolveCaseInsensitivePath(mod.stagingPath, extender->loader);
        const QString launcher = resolveCaseInsensitivePath(game.installPath, extender->launcher);
        if (QFileInfo(loader).isFile() && !QFileInfo(loader).isSymLink() && QFileInfo(game.installPath + "/" + launcher).isFile()
            && !QFileInfo::exists(mod.stagingPath + "/" + launcher))
            QFile::copy(loader, mod.stagingPath + "/" + launcher);
    }
    rememberShippedSettings(mod.stagingPath);
    if (!choices.isEmpty())
        FomodInstaller::saveChoices(mod.stagingPath, choices);
    if (existing != profile->mods.end()) {
        previousStaging = existing->stagingPath;
        if (!carrySettings(game, mod.id, previousStaging, mod.stagingPath)) {
            QDir(mod.stagingPath).removeRecursively();
            return fail(tr("Couldn't copy the files of %1. Check the free space on your disk.").arg(mod.name));
        }
        mod.priority = existing->priority;
        mod.enabled = existing->enabled;
    } else {
        mod.priority = maxPrio + 10;
        mod.enabled = true;
    }

    QString detectedKind;
    mod.files = computeFileMapping(game, mod.id, mod.stagingPath, &detectedKind).values();
    if (game.loaderType == "BG3") {
        // These don't go into the game's folder, but two mods with the same one still clash.
        for (QDirIterator it(mod.stagingPath, {"*.pak"}, QDir::Files, QDirIterator::Subdirectories); it.hasNext();)
            mod.files << "Mods/" + it.nextFileInfo().fileName();
    }
    mod.files.sort();
    mod.installKind = detectedKind;
    if (existing != profile->mods.end())
        *existing = mod;
    else
        profile->mods.append(mod);

    // SMAPI gets its own id, so this goes by the one it was asked for with.
    profile->wanted.removeIf([&](const WantedFile &file) { return file.key() == mod.id || file.key() == metadataHint.id; });

    recomputeConflicts(profile);
    if (!saveState(state, error)) {
        QDir(mod.stagingPath).removeRecursively();
        return false;
    }
    releaseStaging(game.id, {previousStaging});

    if (installedOut)
        *installedOut = mod;
    return true;
}

QString Deployer::newStagingFolder(const QString &gameId, const QString &modId, const QString &version) const {
    const QString root = stagingRoot(gameId);
    // Neither '@' nor '~' ever comes out of sanitizeModId, so one mod's folder can't pass for another's.
    const QString name = modId + "@" + sanitizeModId(version);
    QString folder = childFile(root, name);
    for (int n = 2; !folder.isEmpty(); ++n) {
        releaseStaging(gameId, {folder}); // left by an install that was cut short
        if (!QFileInfo::exists(folder))
            return folder;
        folder = childFile(root, name + "~" + QString::number(n));
    }
    return {};
}

void Deployer::rememberShippedSettings(const QString &folder) {
    QJsonObject shipped;
    const QDateTime now = QDateTime::currentDateTime();
    QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (!isSettingsFile(path) || it.fileInfo().size() > kMaxSettingBytes)
            continue;
        shipped.insert(QDir(folder).relativeFilePath(path), sha256File(path));
        // Anything newer than this was written by the game or the user.
        QFile file(path);
        if (file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
            file.setFileTime(now, QFileDevice::FileModificationTime);
    }
    writeJson(folder + "/" + kShippedSettings, shipped, nullptr);
}

bool Deployer::copyStaged(const QString &from, const QString &to) {
    QDirIterator it(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (!pathStaysInside(from, path))
            continue;
        const QString copy = to + "/" + QDir(from).relativeFilePath(path);
        QDir().mkpath(QFileInfo(copy).absolutePath());
        // Big files can share their space on the disk: settings never are big, and the rest of a
        // mod is only ever replaced.
        if (it.fileInfo().size() >= kWorthSharing && !isSettingsFile(path)
            && ::link(QFile::encodeName(path).constData(), QFile::encodeName(copy).constData()) == 0)
            continue;
        if (!QFile::copy(path, copy))
            return false;
    }
    return QDir().mkpath(to);
}

bool Deployer::carrySettings(const GameEntry &game, const QString &modId, const QString &from, const QString &to) const {
    if (!QDir(from).exists())
        return true;
    // Where the game replaced a link by a file of its own, that file has the latest settings.
    QHash<QString, QString> inGame;
    const QJsonObject record = readJsonObject(deploymentRecordPath(game.id));
    const QJsonObject linked = record.value("settings").toObject();
    const QStringList gamesOwn = strings(record.value("backups"));
    for (auto it = linked.begin(); it != linked.end(); ++it) {
        const QFileInfo now(record.value("installPath").toString() + "/" + it.key());
        if (now.isFile() && !now.isSymLink() && !gamesOwn.contains(it.key()))
            inGame.insert(fromStored(game.id, it.value().toString()), now.filePath());
    }

    static const QSet<QString> surelySettings = {"cfg", "ini", "toml", "conf"};
    const bool isKnown = QFileInfo::exists(from + "/" + kShippedSettings);
    const QJsonObject shipped = readJsonObject(from + "/" + kShippedSettings);
    const QHash<QString, QString> oldTargets = computeFileMapping(game, modId, from, nullptr);
    QHash<QString, QString> places; // path in the game -> file in the new version
    const QHash<QString, QString> newTargets = computeFileMapping(game, modId, to, nullptr);
    for (auto it = newTargets.begin(); it != newTargets.end(); ++it)
        places.insert(it.value().toLower(), it.key());
    for (auto it = oldTargets.begin(); it != oldTargets.end(); ++it) {
        const QString old = from + "/" + it.key();
        if (!isSettingsFile(old) || QFileInfo(old).size() > kMaxSettingBytes)
            continue;
        const QString source = inGame.value(old, old);
        // Mods from before Modbox kept the hashes can't tell, so only what is surely a setting stays.
        if (isKnown ? sha256File(source) == shipped.value(it.key()).toString() : !surelySettings.contains(QFileInfo(old).suffix().toLower()))
            continue;
        const QString place = to + "/" + places.value(it.value().toLower(), it.key());
        if (!sameContents(source, place) && !replaceWithCopy(source, place))
            return false;
    }
    return true;
}

bool Deployer::replaceWithCopy(const QString &from, const QString &to) {
    QFile in(from);
    QDir().mkpath(QFileInfo(to).absolutePath());
    QSaveFile out(to);
    out.setDirectWriteFallback(false);
    return in.open(QIODevice::ReadOnly) && out.open(QIODevice::WriteOnly) && out.write(in.readAll()) == in.size() && out.commit();
}

bool Deployer::setModEnabled(const QString &gameId, const QString &profileName, const QString &modId, bool enabled, QString *error) const {
    return updateState(gameId, [&](GameModState &state) {
        ProfileEntry *p = profileToChange(state, profileName, error);
        if (!p)
            return false;
        for (ModEntry &m : p->mods) {
            if (m.id == modId) {
                m.enabled = enabled;
                recomputeConflicts(p);
                return true;
            }
        }
        if (error)
            *error = tr("%1 isn't in this pack.").arg(modId);
        return false;
    }, error);
}

bool Deployer::moveModPriority(const QString &gameId, const QString &profileName, const QString &modId, int delta, QString *error) const {
    return updateState(gameId, [&](GameModState &state) {
        ProfileEntry *p = profileToChange(state, profileName, error);
        if (!p)
            return false;

        // Sort by priority ascending first, swap neighbor, then renumber cleanly.
        std::sort(p->mods.begin(), p->mods.end(), [](const ModEntry &a, const ModEntry &b) {
            return a.priority < b.priority;
        });
        const auto mod = std::find_if(p->mods.begin(), p->mods.end(), [&](const ModEntry &m) { return m.id == modId; });
        if (mod == p->mods.end()) {
            if (error)
                *error = tr("%1 isn't in this pack.").arg(modId);
            return false;
        }
        const qsizetype idx = mod - p->mods.begin(), target = idx + delta;
        if (target >= 0 && target < p->mods.size()) {
            p->mods.swapItemsAt(idx, target);
            for (int i = 0; i < p->mods.size(); ++i)
                p->mods[i].priority = (i + 1) * 10;
            recomputeConflicts(p);
        }
        return true;
    }, error);
}

bool Deployer::setModAfter(const QString &gameId, const QString &profileName, const QString &modId, const QString &afterModId, QString *error) const {
    return updateState(gameId, [&](GameModState &state) {
        ProfileEntry *p = profileToChange(state, profileName, error);
        if (!p)
            return false;
        std::sort(p->mods.begin(), p->mods.end(), [](const ModEntry &a, const ModEntry &b) {
            return a.priority < b.priority;
        });
        auto findIdx = [&](const QString &id) -> qsizetype {
            for (qsizetype i = 0; i < p->mods.size(); ++i) {
                if (p->mods[i].id == id)
                    return i;
            }
            return -1;
        };
        const qsizetype from = findIdx(modId);
        const qsizetype after = findIdx(afterModId);
        if (from < 0 || after < 0) {
            if (error)
                *error = tr("%1 isn't in this pack.").arg(from < 0 ? modId : afterModId);
            return false;
        }
        if (from < after) {
            const ModEntry moving = p->mods.takeAt(from);
            p->mods.insert(after, moving);
            for (int i = 0; i < p->mods.size(); ++i)
                p->mods[i].priority = (i + 1) * 10;
            recomputeConflicts(p);
        }
        return true;
    }, error);
}

bool Deployer::reorderProfileMods(const QString &gameId, const QString &profileName, const QStringList &orderedModIds, QString *error) const {
    return updateState(gameId, [&](GameModState &state) {
        ProfileEntry *p = profileToChange(state, profileName, error);
        if (!p)
            return false;
        QHash<QString, int> rank;
        for (int i = 0; i < orderedModIds.size(); ++i)
            rank.insert(orderedModIds[i], i);
        std::stable_sort(p->mods.begin(), p->mods.end(), [&](const ModEntry &a, const ModEntry &b) {
            const int ra = rank.value(a.id, orderedModIds.size());
            const int rb = rank.value(b.id, orderedModIds.size());
            return ra != rb ? ra < rb : a.priority < b.priority;
        });
        for (int i = 0; i < p->mods.size(); ++i)
            p->mods[i].priority = (i + 1) * 10;
        recomputeConflicts(p);
        return true;
    }, error);
}

bool Deployer::removeMod(const QString &gameId, const QString &profileName, const QString &modId, QString *error) const {
    const GameLock lock(*this, gameId);
    if (!lock.held(error))
        return false;
    GameModState state = loadState(gameId);
    ProfileEntry *p = profileToChange(state, profileName, error);
    if (!p)
        return false;
    QStringList staged;
    p->mods.removeIf([&](const ModEntry &m) {
        if (m.id != modId)
            return false;
        staged << m.stagingPath;
        return true;
    });
    if (staged.isEmpty()) {
        if (error)
            *error = tr("%1 isn't in this pack.").arg(modId);
        return false;
    }

    recomputeConflicts(p);
    if (!saveState(state, error))
        return false;
    releaseStaging(gameId, staged);
    return true;
}

void Deployer::releaseStaging(const QString &gameId, const QStringList &folders) const {
    const QString stagedRoot = stagingRoot(gameId);
    if (stagedRoot.isEmpty())
        return;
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
    for (const QString &key : recordKeys(gameId)) {
        const QJsonObject record = readJsonObject(deploymentRecordPath(key));
        if (QFileInfo::exists(deploymentRecordPath(key)) && !record.contains("staging"))
            return;
        for (const QString &folder : strings(record.value("staging")))
            inUse.insert(QDir::cleanPath(fromStored(gameId, folder)));
    }

    for (const QString &folder : folders) {
        const QString path = QDir::cleanPath(folder);
        if (!folder.isEmpty() && !inUse.contains(path) && QFileInfo(path).absolutePath() == QDir::cleanPath(stagedRoot))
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
        QSet<QString> own; // It can hold one file twice, as "Textures/a.dds" and "textures/a.dds"
        for (const QString &f : m.files)
            own.insert(f.toLower());
        for (const QString &f : std::as_const(own))
            ownersByPath[f].append(m.id);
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

QStringList Deployer::recordKeys(const QString &gameId) const {
    QStringList keys{gameId};
    for (const QFileInfo &file : QDir(m_dataRoot + "/deployments").entryInfoList({"*.json"}, QDir::Files)) {
        if (file.completeBaseName().startsWith(gameId + "~"))
            keys << file.completeBaseName();
    }
    return keys;
}

QString Deployer::recordedFolder(const GameEntry &game, const QJsonObject &record) const {
    const bool isHere = QDir(game.installPath).exists();
    if (const QString path = record.value("installPath").toString(); !path.isEmpty()) {
        const bool isThere = QDir(path).exists();
        // The library was moved, links and all.
        if (isHere && (!isThere || !hasLinksOf(game.id, record, path)) && hasLinksOf(game.id, record, game.installPath))
            return game.installPath;
        return isThere ? path : QString();
    }
    // Records from before they kept the path. The game may have been found under another of its
    // own folders since, and the links tell which one it was.
    if (!record.isEmpty() && !hasLinksOf(game.id, record, game.installPath)) {
        const QString parent = QFileInfo(game.installPath).path();
        QStringList others{parent, QFileInfo(parent).path()};
        for (const QFileInfo &sub : QDir(game.installPath).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
            others << sub.filePath();
        for (const QString &folder : std::as_const(others)) {
            if (hasLinksOf(game.id, record, folder))
                return folder;
        }
    }
    return isHere ? game.installPath : QString();
}

bool Deployer::setAside(const QString &gameId) const {
    if (backupRoot(gameId).isEmpty() || deploymentRecordPath(gameId).isEmpty())
        return false;
    QString key;
    for (int n = 2; key.isEmpty() || QFileInfo::exists(deploymentRecordPath(key)); ++n) {
        key = gameId + "~" + QString::number(n);
        if (backupRoot(key).isEmpty() || deploymentRecordPath(key).isEmpty())
            return false;
    }
    // The originals go first. Cut short after that, the record is still found and set aside again.
    const QString originals = backupRoot(gameId);
    if (QFileInfo::exists(originals)) {
        removeEmptyFolders(backupRoot(key));
        if (!QDir().rename(originals, backupRoot(key)))
            return false;
    }
    return QDir().rename(deploymentRecordPath(gameId), deploymentRecordPath(key));
}

QStringList Deployer::deployedOverrides(const GameEntry &game) const {
    const GameModState state = loadState(game.id);
    const ProfileEntry *profile = state.findProfile(state.deployedProfile);
    return profile ? ProtonBridge::inspect(game, *profile, m_dataRoot).effectiveOverrides : QStringList();
}

bool Deployer::isRunning(const GameEntry &game, QString *message) {
    if (!GameWatch::anyRunning(game))
        return false;
    *message = tr("%1 is running. Quit it first: Modbox doesn't change a game's files while it uses them.").arg(game.title);
    return true;
}

DeployResult Deployer::undeploy(const GameEntry &game, bool unpatchProton) const {
    DeployResult res;
    if (isRunning(game, &res.message))
        return res;
    const GameLock lock(*this, game.id);
    if (!lock.held(&res.message))
        return res;
    const DeployResult others = restoreOthers(game);
    if (!others.ok)
        return others;
    res = restoreGame(game, unpatchProton);
    return addNotice(res, others.notice);
}

DeployResult Deployer::addNotice(DeployResult res, const QString &notice) {
    if (!notice.isEmpty()) {
        res.notice += (res.notice.isEmpty() ? "" : "\n") + notice;
        res.message += "\n" + notice;
    }
    return res;
}

DeployResult Deployer::restoreOthers(const GameEntry &game) const {
    DeployResult res;
    res.ok = true;
    const QString folder = QFileInfo(game.installPath).canonicalFilePath();
    for (const QFileInfo &file : QDir(m_dataRoot + "/deployments").entryInfoList({"*.json"}, QDir::Files)) {
        const QJsonObject record = readJsonObject(file.filePath());
        GameEntry other;
        other.id = record.value("gameId").toString();
        if (folder.isEmpty() || other.id.isEmpty() || other.id == game.id)
            continue;
        other.title = record.value("title").toString();
        other.installPath = record.value("installPath").toString();
        other.protonPrefix = record.value("protonPrefix").toString();
        if (other.installPath.isEmpty() ? !hasLinksOf(other.id, record, folder) : QFileInfo(other.installPath).canonicalFilePath() != folder)
            continue;
        if (other.installPath.isEmpty())
            other.installPath = folder;
        const GameLock lock(*this, other.id);
        if (!lock.held(&res.message)) {
            res.ok = false;
            return res;
        }
        const DeployResult undone = restoreGame(other, true);
        if (!undone.ok)
            return undone;
        res = addNotice(res, undone.notice);
    }
    return res;
}

DeployResult Deployer::restoreGame(const GameEntry &game, bool unpatchProton) const {
    DeployResult res;
    res.ok = true;
    QFile::remove(me3ProfilePath(game.id));
    const QStringList overrides = unpatchProton ? deployedOverrides(game) : QStringList();
    QStringList staged;
    for (const QString &key : recordKeys(game.id)) {
        const QJsonObject record = readJsonObject(deploymentRecordPath(key));
        const QString folder = recordedFolder(game, record);
        if (!folder.isEmpty()) {
            const DeployResult undone = restoreFolder(game, key, record, folder, &staged);
            if (!undone.ok)
                return undone;
            res = addNotice(res, undone.notice);
        } else if (key == game.id && (QFileInfo::exists(deploymentRecordPath(key)) || QFileInfo::exists(backupRoot(key)))) {
            // Without the folder (an unplugged drive) there is nothing to restore into, and the
            // record and the originals have to wait for it to come back.
            const QString path = record.value("installPath").toString(game.installPath);
            res.ok = false;
            res.message = tr("The mods are in %1, but that folder can't be found. Connect its drive and try again. Modbox keeps the original files until then.").arg(path);
            return res;
        }
    }

    QString protonError;
    if (unpatchProton && !game.protonPrefix.isEmpty())
        ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg", game.id, &protonError, overrides);

    GameModState state = loadState(game.id);
    QString saveError;
    if (!state.deployedProfile.isEmpty() || !state.deployedFingerprint.isEmpty()) {
        state.deployedProfile.clear();
        state.deployedFingerprint.clear();
        saveState(state, &saveError);
    }
    staged.removeDuplicates();
    releaseStaging(game.id, staged);

    const QString notice = res.notice;
    res.notice.clear();
    res.message = tr("The original game is back. Your mods are still in Modbox.");
    return addNotice(addNotice(addNotice(res, notice), protonError), saveError);
}

DeployResult Deployer::restoreFolder(const GameEntry &game, const QString &key, const QJsonObject &record, const QString &folder, QStringList *staged) const {
    DeployResult res;
    const QDir backups(backupRoot(key));
    QStringList failed;
    for (const QString &path : strings(record.value("staging")))
        *staged << fromStored(game.id, path);

    // Links outside the game folder, which Balatro and Baldur's Gate 3 have. Early versions made one for
    // Balatro and didn't write it down.
    QJsonArray outside = record.value("outside").toArray();
    if (!record.isEmpty() && !record.contains("outside") && game.loaderType == "Lovely" && !game.protonPrefix.isEmpty())
        outside.append(QJsonObject{{"path", balatroMods(game)}, {"target", folder + "/Mods"}});
    for (const QJsonValue &v : std::as_const(outside)) {
        const QString path = v.toObject().value("path").toString();
        const QFileInfo link(path);
        if (link.isSymLink() && QDir::cleanPath(link.symLinkTarget()) == QDir::cleanPath(v.toObject().value("target").toString())
            && !QFile::remove(path))
            failed << path;
    }
    // Put the originals back later; first remove the links Modbox made. Anything else found there
    // now was put there by the game, Steam or the user.
    const QString stagingRootPath = stagingRoot(game.id);
    const QString stagingPrefix = stagingRootPath.isEmpty() ? QString() : QDir::cleanPath(stagingRootPath) + "/";
    const QString stagingMarker = childFile(QStringLiteral("/staging"), game.id);
    const QJsonObject settings = record.value("settings").toObject(), copies = record.value("copies").toObject();
    // A file that was the game's own to begin with may not have been set aside yet, or be back already.
    const QStringList hadOriginal = strings(record.value("backups"));
    const QSet<QString> gamesOwn(hadOriginal.begin(), hadOriginal.end());
    for (const QString &rel : strings(record.value("deployed"))) {
        if (!isSafeRelativePath(rel))
            continue;
        const QString fullPath = folder + "/" + rel;
        const QFileInfo fi(fullPath);
        if (fi.isFile() && !fi.isSymLink() && settings.contains(rel) && !gamesOwn.contains(rel)) {
            // The game replaced the link to a mod's settings with a file of its own. Those are the
            // user's settings, so the mod gets them; left here, the next deploy would hide them.
            const QString stagedFile = fromStored(game.id, settings.value(rel).toString());
            if (QFileInfo(stagedFile).dir().exists() && moveFile(fullPath, stagedFile) && !record.contains("folders"))
                removeEmptyParents(fullPath, folder);
            continue;
        }
        if (copies.contains(rel)) {
            QFile::remove(fullPath + kUnfinished);
            // It is the game's own file while that isn't set aside, and someone else's if it is a different one.
            const bool isOurs = !gamesOwn.contains(rel) || QFileInfo::exists(backups.filePath(rel));
            if (fi.isFile() && isOurs && sameContents(fullPath, fromStored(game.id, copies.value(rel).toString())) && !QFile::remove(fullPath))
                failed << rel;
            continue;
        }
        if (!fi.isSymLink())
            continue;
        const QString target = QDir::cleanPath(fi.symLinkTarget());
        // A dead link into a staging folder is ours too, from before Modbox's data was moved.
        if (!isOurLink(fi) && (fi.exists() || stagingMarker.isEmpty() || !target.contains(stagingMarker + "/")))
            continue;
        if (!stagingPrefix.isEmpty() && target.startsWith(stagingPrefix))
            *staged << stagingPrefix + target.mid(stagingPrefix.size()).section('/', 0, 0);
        if (!QFile::remove(fullPath) && QFileInfo(fullPath).isSymLink())
            failed << rel;
        else if (!record.contains("folders")) // records from before they listed the folders
            removeEmptyParents(fullPath, folder);
    }

    // Revert only Modbox's own lines in Creation Engine plugins.txt, preserving anything the user or game wrote.
    if (const QString pluginsPath = record.value("pluginsTxtPath").toString(); !pluginsPath.isEmpty()) {
        QString pluginsErr;
        if (!revertCreationEnginePlugins(record, &pluginsErr))
            failed << QFileInfo(pluginsPath).fileName();
    }
    if (const QJsonObject loose = record.value("looseFiles").toObject(); !revertLooseFiles(loose, nullptr))
        failed << QFileInfo(loose.value("path").toString()).fileName();
    if (const QJsonObject list = record.value("bg3List").toObject(); !revertBg3List(list))
        failed << QFileInfo(list.value("path").toString()).fileName();
    for (const QString &path : strings(record.value("outsideFolders")))
        QDir().rmdir(path);

    // Put the originals back. The backup folder itself says which, so even a deploy that died
    // before finishing its record gets undone.
    QStringList originals, kept;
    QDirIterator it(backups.path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo entry(it.next());
        if (entry.isSymLink() || !entry.isDir())
            originals << backups.relativeFilePath(entry.filePath());
    }
    const QString keptGame = childFile(m_dataRoot + "/kept", game.id);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH.mm.ss"));
    QString keptFolder = childFile(keptGame, stamp);
    for (int n = 2; !keptFolder.isEmpty() && QFileInfo::exists(keptFolder); ++n)
        keptFolder = childFile(keptGame, stamp + QStringLiteral(" (%1)").arg(n));
    for (const QString &rel : std::as_const(originals)) {
        const QString original = backups.filePath(rel);
        const QString place = folder + "/" + rel;
        const QFileInfo now(place);
        bool ok;
        if (rel.endsWith(kUnfinished) || (!now.isSymLink() && !QFileInfo(original).isSymLink() && sameContents(original, place))) {
            ok = QFile::remove(original);
        } else if ((now.exists() || now.isSymLink()) && !isOurLink(now)) {
            // Steam or the game wrote a newer file since. It stays, but only the user can say
            // whether the older one still matters.
            ok = !keptFolder.isEmpty() && moveFile(original, keptFolder + "/" + rel);
            if (ok)
                kept << rel;
        } else {
            ok = moveFile(original, place);
        }
        if (!ok)
            failed << rel;
    }
    if (kept.size() == 1)
        res.notice = tr("%1 changed while mods were on. The new file is in the game, and the original is in %2.").arg(kept.first(), keptFolder);
    else if (!kept.isEmpty())
        res.notice = tr("%1 and %2 more files changed while mods were on. The new ones are in the game, and the originals are in %3.")
                         .arg(kept.first()).arg(kept.size() - 1).arg(keptFolder);
    if (!failed.isEmpty()) {
        // The record and the backups stay, so trying again finishes the job.
        const QString notice = res.notice;
        res.notice.clear();
        res.message = tr("Couldn't put %1 back in the game. Check that you can write there and try again.").arg(failed.first());
        return addNotice(res, notice);
    }

    // Folders go when Modbox made them and nothing else has moved in. The game's own stay, even empty.
    QStringList folders = strings(record.value("folders"));
    std::sort(folders.begin(), folders.end(), std::greater<>()); // the ones inside first
    for (const QString &rel : std::as_const(folders)) {
        if (isSafeRelativePath(rel))
            QDir().rmdir(folder + "/" + rel);
    }
    removeEmptyFolders(backups.path());
    passOnSettings(game, record);
    QFile::remove(deploymentRecordPath(key));
    res.ok = true;
    return res;
}

void Deployer::passOnSettings(const GameEntry &game, const QJsonObject &record) const {
    const GameModState state = loadState(game.id);
    const ProfileEntry *profile = state.findProfile(state.deployedProfile.isEmpty() ? record.value("profile").toString() : state.deployedProfile);
    if (!profile)
        return;
    QHash<QString, QHash<QString, QString>> placesOf; // mod -> path in the game -> its newer file
    const QJsonObject settings = record.value("settings").toObject();
    const QString prefix = stagingRoot(game.id) + "/";
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        const QFileInfo old(fromStored(game.id, it.value().toString()));
        const QString folder = old.filePath().startsWith(prefix) ? old.filePath().mid(prefix.size()).section('/', 0, 0) : QString();
        const auto mod = std::find_if(profile->mods.cbegin(), profile->mods.cend(),
                                      [&](const ModEntry &m) { return m.id == folder.left(folder.lastIndexOf('@')); });
        if (mod == profile->mods.cend() || mod->stagingPath == prefix + folder || !old.isFile())
            continue;
        if (!placesOf.contains(mod->id)) {
            const QHash<QString, QString> targets = computeFileMapping(game, mod->id, mod->stagingPath, nullptr);
            for (auto t = targets.begin(); t != targets.end(); ++t)
                placesOf[mod->id].insert(t.value().toLower(), mod->stagingPath + "/" + t.key());
        }
        // Installing the new version brought the settings over; this catches what was changed after that.
        const QString place = placesOf.value(mod->id).value(it.key().toLower());
        if (!place.isEmpty() && old.lastModified() > QFileInfo(place).lastModified() && !sameContents(old.filePath(), place))
            replaceWithCopy(old.filePath(), place);
    }
}

QString Deployer::balatroMods(const GameEntry &game) {
    return game.protonPrefix + "/" + resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/AppData/Roaming/Balatro/Mods");
}

// Balatro looks for mods in its own data folder, not next to the game. They are linked one by one,
// so a Mods folder the user keeps there stays as it is.
QString Deployer::linkBalatroMods(const GameEntry &game, const QStringList &files, QJsonObject *record, QStringList *notices) const {
    QMap<QString, QString> entries; // name in Balatro's Mods -> path in the game's
    for (const QString &file : files) {
        if (file.section('/', 0, 0).compare("Mods", Qt::CaseInsensitive) == 0 && file.contains('/'))
            entries.insert(file.section('/', 1, 1), game.installPath + "/" + file.section('/', 0, 1));
    }
    if (entries.isEmpty())
        return {};

    QJsonArray links, folders;
    const QString mods = balatroMods(game), gameMods = entries.first().section('/', 0, -2);
    const QFileInfo info(mods);
    const bool isLink = info.isSymLink();
    if (isLink && QDir::cleanPath(info.symLinkTarget()) == QDir::cleanPath(gameMods)) {
        // Early versions linked the whole folder. While its target is missing it can't be anyone else's.
        if (!info.exists())
            links.append(QJsonObject{{"path", mods}, {"target", gameMods}});
    } else if ((isLink || info.exists()) && !info.isDir()) {
        return tr("Balatro's Mods folder, %1, leads nowhere. Remove it and try again.").arg(mods);
    } else {
        for (QString folder = mods; !QFileInfo::exists(folder) && folder.size() > game.protonPrefix.size(); folder = QFileInfo(folder).path())
            folders.append(folder);
        QHash<QString, QString> there;
        for (const QString &name : QDir(mods).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
            there.insert(name.toLower(), name);
        QStringList skipped;
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            const QString path = mods + "/" + it.key();
            const QFileInfo own(mods + "/" + there.value(it.key().toLower(), it.key()));
            if ((own.exists() || own.isSymLink()) && !(own.isSymLink() && QDir::cleanPath(own.symLinkTarget()) == QDir::cleanPath(it.value())))
                skipped << own.fileName();
            else
                links.append(QJsonObject{{"path", path}, {"target", it.value()}});
        }
        if (!skipped.isEmpty())
            *notices << tr("Balatro's Mods folder already has %1, so your own copy is used.").arg(skipped.join(", "));
    }
    record->insert("outside", links);
    record->insert("outsideFolders", folders);
    return {};
}

// Parts of the game that it loads by itself.
static bool isStockMaster(const QString &name) {
    static const QSet<QString> masters = {
        "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm",
        "fallout4.esm", "dlcrobot.esm", "dlcworkshop01.esm", "dlccoast.esm", "dlcworkshop02.esm", "dlcworkshop03.esm", "dlcnukaworld.esm",
        "starfield.esm", "falloutnv.esm", "fallout3.esm", "oblivion.esm",
        "deadmoney.esm", "honesthearts.esm", "oldworldblues.esm", "lonesomeroad.esm", "gunrunnersarsenal.esm",
        "caravanpack.esm", "classicpack.esm", "mercenarypack.esm", "tribalpack.esm",
    };
    return masters.contains(name);
}

// The name these games use for their folders in the user's documents and settings.
static QString bethesdaFolder(const GameEntry &game, bool *usesAsteriskOut) {
    QString profileFolder;
    bool usesAsterisk = true;

    const QString domain = game.nexusDomain.toLower();
    const QDir dataDir(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, "Data"));
    if (game.appId == "489830" || domain == "skyrimspecialedition" || QFileInfo::exists(game.installPath + "/SkyrimSE.exe")) {
        profileFolder = QStringLiteral("Skyrim Special Edition");
        usesAsterisk = true;
    } else if (game.appId == "72850" || domain == "skyrim" || QFileInfo::exists(game.installPath + "/TESV.exe")) {
        profileFolder = QStringLiteral("Skyrim");
        usesAsterisk = false;
    } else if (game.appId == "377160" || domain == "fallout4" || dataDir.exists("Fallout4.esm")) {
        profileFolder = QStringLiteral("Fallout4");
        usesAsterisk = true;
    } else if (game.appId == "1716740" || domain == "starfield" || dataDir.exists("Starfield.esm")) {
        profileFolder = QStringLiteral("Starfield");
        usesAsterisk = true;
    } else if (game.appId == "22380" || domain == "newvegas" || dataDir.exists("FalloutNV.esm")) {
        profileFolder = QStringLiteral("FalloutNV");
        usesAsterisk = false;
    } else if (game.appId == "22300" || game.appId == "22370" || domain == "fallout3" || dataDir.exists("Fallout3.esm")) {
        profileFolder = QStringLiteral("Fallout3");
        usesAsterisk = false;
    } else if (game.appId == "22330" || domain == "oblivion" || dataDir.exists("Oblivion.esm")) {
        profileFolder = QStringLiteral("Oblivion");
        usesAsterisk = false;
    } else if (dataDir.exists("Skyrim.esm")) {
        profileFolder = QStringLiteral("Skyrim Special Edition");
        usesAsterisk = true;
    }

    if (usesAsteriskOut)
        *usesAsteriskOut = usesAsterisk;
    return profileFolder;
}

QString Deployer::myGamesFolder(const GameEntry &game) {
    return game.loaderType == "CreationEngine" ? bethesdaFolder(game, nullptr) : QString();
}

QString Deployer::creationEnginePluginsTxt(const GameEntry &game, bool *usesAsteriskOut) {
    bool usesAsterisk = true;
    const QString folder = bethesdaFolder(game, &usesAsterisk);
    if (usesAsteriskOut)
        *usesAsteriskOut = usesAsterisk;
    if (folder.isEmpty() || game.protonPrefix.isEmpty())
        return {};
    // The newer games write it with a capital letter.
    return game.protonPrefix + "/"
           + resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/AppData/Local/" + folder
                                                               + (usesAsterisk ? "/Plugins.txt" : "/plugins.txt"));
}

// A plugin or mod only works after the ones it is made for, so those move up to just before it.
static QStringList mastersFirst(const QStringList &files, const QHash<QString, QString> &writtenOf, const QHash<QString, QStringList> &mastersOf) {
    QHash<QString, QString> fileOf;
    for (const QString &file : files)
        fileOf.insert(writtenOf.value(file).toLower(), file);
    QStringList sorted;
    QSet<QString> seen; // Also ends a circle, which the game can't load in any order
    const std::function<void(const QString &)> add = [&](const QString &file) {
        if (seen.contains(file))
            return;
        seen.insert(file);
        for (const QString &master : mastersOf.value(file)) {
            if (const QString needed = fileOf.value(master); !needed.isEmpty())
                add(needed);
        }
        sorted << file;
    };
    for (const QString &file : files)
        add(file);
    return sorted;
}

// Where Baldur's Gate 3 keeps mods and its list of them. It also has a version for Linux, made for the Steam Deck.
static QString bg3Folder(const GameEntry &game) {
    const QString name = QStringLiteral("Larian Studios/Baldur's Gate 3");
    const QDir bin(game.installPath + "/bin");
    if (bin.exists("bg3") && !bin.exists("bg3.exe") && !bin.exists("bg3_dx11.exe"))
        return QDir::homePath() + "/.local/share/" + name;
    if (game.protonPrefix.isEmpty() || !QFileInfo::exists(game.protonPrefix + "/user.reg"))
        return {};
    return game.protonPrefix + "/" + Deployer::resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/AppData/Local/" + name);
}

static bool writeWhole(const QString &path, const QByteArray &text) {
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    return out.open(QIODevice::WriteOnly) && out.write(text) == text.size() && out.commit();
}

static QByteArray readWhole(const QString &path) {
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

Deployer::Bg3Plan Deployer::planBg3(const GameEntry &game, const QList<ModEntry> &mods, QJsonObject *record, QStringList *notices) const {
    Bg3Plan plan;
    QMap<QString, QString> paks; // Name in lower case -> file. The lower one in the pack wins, as everywhere.
    QStringList order;
    for (const ModEntry &mod : mods) {
        QStringList files;
        for (QDirIterator it(mod.stagingPath, {"*.pak"}, QDir::Files, QDirIterator::Subdirectories); it.hasNext();)
            files << it.next();
        files.sort();
        for (const QString &file : std::as_const(files)) {
            const QString name = QFileInfo(file).fileName().toLower();
            order.removeAll(name);
            order << name;
            paks.insert(name, file);
        }
    }
    if (order.isEmpty())
        return plan;
    const QString folder = bg3Folder(game);
    if (folder.isEmpty()) {
        *notices << tr("The mods aren't turned on in %1 yet. Start the game once, quit it, then click Play with Mods.").arg(game.title);
        return plan;
    }

    QHash<QString, QString> there;
    for (const QFileInfo &file : QDir(folder + "/Mods").entryInfoList(QDir::Files | QDir::System | QDir::Hidden)) {
        if (!isOurLink(file))
            there.insert(file.fileName().toLower(), file.fileName());
    }
    QJsonArray links, folders;
    for (const QString &inside : {QStringLiteral("/PlayerProfiles/Public"), QStringLiteral("/Mods")}) { // The ones inside first
        for (QString missing = folder + inside; !QFileInfo::exists(missing) && missing.size() > game.protonPrefix.size(); missing = QFileInfo(missing).path()) {
            if (missing.startsWith(folder + "/") || inside == "/Mods")
                folders.append(missing);
        }
    }
    QHash<QString, Bg3Mod> byId;
    QStringList ids, skipped;
    for (const QString &name : std::as_const(order)) {
        if (there.contains(name)) {
            skipped << there.value(name);
            continue;
        }
        const QString file = paks.value(name);
        links.append(QJsonObject{{"path", folder + "/Mods/" + QFileInfo(file).fileName()}, {"target", file}});
        if (const Bg3Mod mod = readBg3Pak(file); !mod.id.isEmpty()) {
            ids.removeAll(mod.id);
            ids << mod.id;
            byId.insert(mod.id, mod);
        }
    }
    record->insert("outside", links);
    record->insert("outsideFolders", folders);
    if (!skipped.isEmpty())
        *notices << tr("These are in Baldur's Gate 3 already, so Modbox left them alone: %1").arg(skipped.join(", "));
    if (ids.isEmpty())
        return plan;

    plan.listPath = folder + "/PlayerProfiles/Public/modsettings.lsx";
    const bool isNew = !QFileInfo::exists(plan.listPath);
    const QByteArray before = isNew ? emptyBg3List() : readWhole(plan.listPath);
    bool readable = false;
    const QStringList listed = bg3ListIds(before, &readable);
    if (!readable) {
        plan.error = tr("Modbox can't read the game's list of mods: %1").arg(plan.listPath);
        return plan;
    }
    QHash<QString, QString> self;
    QHash<QString, QStringList> needs;
    QStringList missing;
    for (const QString &id : std::as_const(ids)) {
        self.insert(id, id);
        const Bg3Mod &mod = byId[id];
        for (auto it = mod.needs.cbegin(); it != mod.needs.cend(); ++it) {
            needs[id] << it.key();
            if (!byId.contains(it.key()) && !listed.contains(it.key()))
                missing << tr("%1 needs %2").arg(plainText(mod.name, 80), plainText(it.value().isEmpty() ? it.key() : it.value(), 80));
        }
    }
    QList<Bg3Mod> added;
    QJsonArray addedIds;
    for (const QString &id : mastersFirst(ids, self, needs)) {
        if (listed.contains(id))
            continue; // Added in the game itself
        added << byId.value(id);
        addedIds.append(id);
    }
    if (!missing.isEmpty())
        *notices << tr("Something that a mod needs isn't there: %1. Add what is missing, or turn the mod off.")
                        .arg(missing.mid(0, 3).join(", ") + (missing.size() > 3 ? " (+" + QString::number(missing.size() - 3) + ")" : QString()));
    if (added.isEmpty())
        return plan;
    plan.list = addToBg3List(before, added);
    record->insert("bg3List", QJsonObject{{"path", plan.listPath}, {"ids", addedIds}, {"created", isNew}});
    return plan;
}

// Takes only Modbox's own entries out. The game and the player may have changed the rest since.
bool Deployer::revertBg3List(const QJsonObject &record) {
    const QString path = record.value("path").toString();
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    const QByteArray now = readWhole(path), without = removeFromBg3List(now, strings(record.value("ids")));
    if (record.value("created").toBool() && without == emptyBg3List())
        return QFile::remove(path);
    return without == now || writeWhole(path, without);
}

// The list of plugins is Windows-1252 text. Read as Latin-1, every byte and line end in it stays as it is.
static bool readPluginList(const QString &path, QStringList *lines, QString *error) {
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error)
            *error = Deployer::tr("Couldn't open %1.").arg(path);
        return false;
    }
    *lines = QString::fromLatin1(in.readAll()).split('\n');
    if (lines->last().isEmpty())
        lines->removeLast();
    return true;
}

static bool writePluginList(const QString &path, const QStringList &lines, QString *error) {
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    const QByteArray text = lines.isEmpty() ? QByteArray() : (lines.join('\n') + '\n').toLatin1();
    if (out.open(QIODevice::WriteOnly) && out.write(text) == text.size() && out.commit())
        return true;
    if (error)
        *error = Deployer::tr("Couldn't update %1: %2").arg(QFileInfo(path).fileName(), out.errorString());
    return false;
}

// The plugin a line is about, in lower case, whether it is turned on or not. Empty for a comment.
static QString pluginOf(const QString &line) {
    const QString text = line.trimmed();
    return text.startsWith('#') ? QString() : (text.startsWith('*') ? text.mid(1).trimmed() : text).toLower();
}

// The name in the bytes of that list, or "" if it has a letter that the list can't hold.
static QString windows1252(const QString &name) {
    static const QString high = QString::fromUtf8("€\u0081‚ƒ„…†‡ˆ‰Š‹Œ\u008dŽ\u008f"
                                                  "\u0090‘’“”•–—˜™š›œ\u009džŸ");
    QString out = name.normalized(QString::NormalizationForm_C);
    for (QChar &c : out) {
        if (const qsizetype at = high.indexOf(c); at >= 0)
            c = QChar(0x80 + int(at));
        else if (c.unicode() > 0xff)
            return {};
    }
    return out;
}

Deployer::PluginsTxtPlan Deployer::planCreationEnginePlugins(const GameEntry &game, const QStringList &filesInOrder, const QMap<QString, QString> &staged) {
    PluginsTxtPlan plan;
    QStringList esms, esls, esps;
    QHash<QString, QString> writtenOf;
    QHash<QString, QStringList> mastersOf;
    for (const QString &file : filesInOrder) { // Plugins live directly in Data/
        const QString name = file.section('/', 1), lower = name.toLower();
        if (!file.startsWith("Data/", Qt::CaseInsensitive) || name.contains('/') || !isPluginFile(lower) || isStockMaster(lower))
            continue;
        const QString written = windows1252(name);
        if (written.isEmpty())
            plan.notice = tr("The game can't load %1, because its name has letters that the game's list of mods can't hold.").arg(name);
        const PluginHeaderInfo hdr = readPluginHeader(staged.value(file));
        (hdr.isMaster && !lower.endsWith(".esl") ? esms : lower.endsWith(".esl") ? esls : esps) << file;
        writtenOf.insert(file, written);
        for (const QString &master : hdr.masters)
            mastersOf[file] << master.toLower();
    }
    const QStringList files = mastersFirst(esms + esls + esps, writtenOf, mastersOf);
    static const QSet<QString> sortedByDate = {"FalloutNV", "Fallout3", "Oblivion"};
    if (sortedByDate.contains(bethesdaFolder(game, nullptr)))
        plan.byDate = files;
    if (std::all_of(files.cbegin(), files.cend(), [&](const QString &file) { return writtenOf.value(file).isEmpty(); }))
        return plan;

    bool usesAsterisk = true;
    plan.path = creationEnginePluginsTxt(game, &usesAsterisk);
    if (plan.path.isEmpty() || !QFileInfo::exists(game.protonPrefix + "/user.reg")) {
        plan.path.clear();
        // For a folder added by hand, starting it once doesn't help: nothing tells Modbox where Proton keeps it.
        plan.notice = (game.isCustom && game.protonPrefix.isEmpty() ? tr("The mods aren't turned on in %1 yet.")
                                                                    : tr("The mods aren't turned on in %1 yet. Start the game once, quit it, then click Play with Mods."))
                          .arg(game.title);
        return plan;
    }

    plan.created = !QFileInfo::exists(plan.path);
    if (plan.created)
        plan.lines << QStringLiteral("# Generated by Modbox\r");
    else if (!readPluginList(plan.path, &plan.lines, &plan.error))
        return plan;
    const QString lineEnd = !plan.lines.isEmpty() && !plan.lines.first().endsWith('\r') ? QString() : QStringLiteral("\r");

    QHash<QString, int> lineOf;
    for (int i = 0; i < plan.lines.size(); ++i)
        lineOf.insert(pluginOf(plan.lines[i]), i);
    int last = -1;
    QSet<int> moved;
    for (const QString &file : files) {
        const QString plugin = writtenOf.value(file);
        if (plugin.isEmpty())
            continue;
        for (const QString &master : mastersOf.value(file))
            last = std::max(last, lineOf.value(master, -1)); // Perhaps a mod the player added by hand
        const QString wanted = usesAsterisk ? "*" + plugin : plugin;
        const int at = lineOf.value(plugin.toLower(), -1);
        const QString before = at < 0 ? QString() : plan.lines[at].trimmed();
        if (before.compare(wanted, Qt::CaseInsensitive) == 0) {
            last = std::max(last, at);
            continue;
        }
        QJsonObject entry{{"line", wanted}, {"previous", before}};
        if (at > last) {
            plan.lines[at] = wanted + lineEnd; // It was listed, but turned off
            last = at;
        } else {
            if (at >= 0) { // Listed too early for its place in the pack
                moved.insert(at);
                entry.insert("from", at);
            }
            plan.lines << wanted + lineEnd;
            last = plan.lines.size() - 1;
            lineOf.insert(plugin.toLower(), last);
        }
        plan.entries.append(entry);
        plan.hasChanges = true;
    }
    if (!moved.isEmpty()) {
        QStringList kept;
        for (int i = 0; i < plan.lines.size(); ++i) {
            if (!moved.contains(i))
                kept << plan.lines[i];
        }
        plan.lines = kept;
    }
    return plan;
}

// Two seconds apart, and all of them after what was there before.
void Deployer::datePlugins(const GameEntry &game, const PluginsTxtPlan &plan, const QMap<QString, QString> &staged) {
    if (plan.byDate.isEmpty())
        return;
    const QDir data(game.installPath + "/" + plan.byDate.first().section('/', 0, 0));
    qint64 date = 0;
    for (const QFileInfo &file : data.entryInfoList({"*.esm", "*.esp"}, QDir::Files)) {
        if (!staged.contains(data.dirName() + "/" + file.fileName()))
            date = std::max(date, file.lastModified().toSecsSinceEpoch());
    }
    for (const QString &file : plan.byDate) {
        date += 2;
        const timespec times[2] = {{0, UTIME_OMIT}, {time_t(date), 0}};
        utimensat(AT_FDCWD, QFile::encodeName(staged.value(file)).constData(), times, 0);
    }
}

bool Deployer::applyCreationEnginePlugins(const PluginsTxtPlan &plan, QString *error) {
    if (!plan.hasChanges)
        return true;
    QDir().mkpath(QFileInfo(plan.path).absolutePath());
    return writePluginList(plan.path, plan.lines, error);
}

bool Deployer::revertCreationEnginePlugins(const QJsonObject &record, QString *error) {
    // Fallout 4 replaces plugins.txt by a Plugins.txt of its own, with the same lines in it.
    const QFileInfo written(record.value("pluginsTxtPath").toString());
    const QDir folder = written.dir();
    if (written.fileName().isEmpty() || !folder.exists())
        return true;
    for (const QString &name : folder.entryList(QDir::Files | QDir::Hidden)) {
        if (name.compare(written.fileName(), Qt::CaseInsensitive) == 0 && !revertPluginList(folder.filePath(name), record, error))
            return false;
    }
    return true;
}

bool Deployer::revertPluginList(const QString &path, const QJsonObject &record, QString *error) {
    QStringList lines;
    if (!readPluginList(path, &lines, error))
        return false;

    QHash<QString, QJsonObject> ours;
    for (const QJsonValue &v : record.value("pluginsTxtEntries").toArray())
        ours.insert(pluginOf(v.toObject().value("line").toString()), v.toObject());

    QStringList kept;
    QMap<int, QString> moved;
    for (const QString &line : std::as_const(lines)) {
        const QJsonObject entry = ours.value(pluginOf(line));
        const QString previous = entry.value("previous").toString();
        if (entry.isEmpty()) {
            kept << line;
        } else if (!previous.isEmpty()) {
            const QString back = previous + (line.endsWith('\r') ? "\r" : "");
            if (line.trimmed().compare(entry.value("line").toString(), Qt::CaseInsensitive) != 0)
                kept << line; // It is off again, so the player did that
            else if (entry.contains("from"))
                moved.insert(entry.value("from").toInt(), back);
            else
                kept << back;
        }
    }
    for (auto it = moved.cbegin(); it != moved.cend(); ++it)
        kept.insert(std::min<qsizetype>(std::max(it.key(), 0), kept.size()), it.value());

    const bool onlyComments = std::all_of(kept.cbegin(), kept.cend(), [](const QString &line) { return pluginOf(line).isEmpty(); });
    if (record.value("pluginsTxtCreated").toBool() && onlyComments) {
        if (QFile::remove(path) || !QFileInfo::exists(path))
            return true;
        if (error)
            *error = tr("Couldn't remove %1.").arg(path);
        return false;
    }
    return kept == lines || writePluginList(path, kept, error);
}

static int archiveSection(const QStringList &lines, int *end) {
    int start = -1;
    *end = lines.size();
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = QString(lines[i]).remove(QStringLiteral("\u00ef\u00bb\u00bf")).trimmed(); // Some editors put a mark at the start
        if (!line.startsWith('['))
            continue;
        if (start >= 0) {
            *end = i;
            break;
        }
        if (line.compare("[Archive]", Qt::CaseInsensitive) == 0)
            start = i;
    }
    return start;
}

static int iniLine(const QStringList &lines, int start, int end, const QString &key) {
    for (int i = start + 1; i < end; ++i) {
        if (lines[i].contains('=') && lines[i].section('=', 0, 0).trimmed().compare(key, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

Deployer::LooseFilesPlan Deployer::planLooseFiles(const GameEntry &game, const QStringList &files) {
    LooseFilesPlan plan;
    const bool any = std::any_of(files.cbegin(), files.cend(), [](const QString &file) {
        return file.startsWith("Data/", Qt::CaseInsensitive) && file.count('/') > 1;
    });
    const QString folder = any ? bethesdaFolder(game, nullptr) : QString();
    const bool isFallout3 = folder == "Fallout3";
    if (!isFallout3 && folder != "Fallout4" && folder != "Starfield")
        return plan;
    const QString notYet = tr("The mods aren't turned on in %1 yet. Start the game once, quit it, then click Play with Mods.").arg(game.title);
    if (game.protonPrefix.isEmpty() || !QFileInfo::exists(game.protonPrefix + "/user.reg")) {
        plan.notice = game.isCustom && game.protonPrefix.isEmpty() ? tr("The mods aren't turned on in %1 yet.").arg(game.title) : notYet;
        return plan;
    }
    const auto find = [&](const QString &documents) {
        return game.protonPrefix + "/" + resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/" + documents + "/My Games/" + folder);
    };
    QString place = find("Documents");
    if (const QString older = find("My Documents"); !QFileInfo::exists(place) && QFileInfo::exists(older))
        place = older;
    const QString path = place + "/" + resolveCaseInsensitivePath(place, isFallout3 ? QStringLiteral("Fallout.ini") : folder + "Custom.ini");
    const bool created = !QFileInfo::exists(path);
    if (created && isFallout3) { // It has no file for changes, and makes this one itself
        plan.notice = notYet;
        return plan;
    }
    if (!created && !readPluginList(path, &plan.lines, &plan.error))
        return plan;
    const QString lineEnd = !plan.lines.isEmpty() && !plan.lines.first().endsWith('\r') ? QString() : QStringLiteral("\r");

    QList<QPair<QString, QString>> wanted{{"bInvalidateOlderFiles", "1"}};
    if (!isFallout3)
        wanted.append(qMakePair(QStringLiteral("sResourceDataDirsFinal"), QString()));
    int end = 0, start = archiveSection(plan.lines, &end);
    const bool newSection = start < 0;
    if (newSection) {
        start = plan.lines.size();
        plan.lines << "[Archive]" + lineEnd;
        end = start + 1;
    }
    QJsonArray entries;
    for (const auto &[key, value] : std::as_const(wanted)) {
        const int at = iniLine(plan.lines, start, end, key);
        if (at >= 0 && plan.lines[at].section('=', 1).trimmed() == value)
            continue;
        const QString line = key + "=" + value + lineEnd;
        entries.append(QJsonObject{{"key", key}, {"value", value}, {"previous", at < 0 ? QString() : plan.lines[at].trimmed()}});
        if (at >= 0) {
            plan.lines[at] = line;
        } else {
            int behind = end;
            while (behind > start + 1 && plan.lines[behind - 1].trimmed().isEmpty())
                --behind;
            plan.lines.insert(behind, line);
            ++end;
        }
    }
    if (!entries.isEmpty())
        plan.record = {{"path", path}, {"created", created}, {"newSection", newSection}, {"entries", entries}};
    return plan;
}

bool Deployer::revertLooseFiles(const QJsonObject &record, QString *error) {
    const QString path = record.value("path").toString();
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    QStringList lines;
    if (!readPluginList(path, &lines, error))
        return false;
    const QStringList before = lines;
    int end = 0;
    const int start = archiveSection(lines, &end);
    if (start < 0)
        return true;
    for (const QJsonValue &v : record.value("entries").toArray()) {
        const QJsonObject entry = v.toObject();
        const int at = iniLine(lines, start, end, entry.value("key").toString());
        if (at < 0 || lines[at].section('=', 1).trimmed() != entry.value("value").toString())
            continue; // The player changed it since
        if (const QString previous = entry.value("previous").toString(); !previous.isEmpty()) {
            lines[at] = previous + (lines[at].endsWith('\r') ? "\r" : "");
        } else {
            lines.removeAt(at);
            --end;
        }
    }
    const auto blank = [](const QString &line) { return line.trimmed().isEmpty(); };
    if (record.value("newSection").toBool() && std::all_of(lines.cbegin() + start + 1, lines.cbegin() + end, blank))
        lines.removeAt(start);
    if (record.value("created").toBool() && std::all_of(lines.cbegin(), lines.cend(), blank)) {
        if (QFile::remove(path) || !QFileInfo::exists(path))
            return true;
        if (error)
            *error = tr("Couldn't remove %1.").arg(path);
        return false;
    }
    return lines == before || writePluginList(path, lines, error);
}

// Tells a mod's installer which other mods and parts of the game are there, so it can pick its patches.
FomodFileState Deployer::fileStates(const GameEntry &game, const QString &profileName, const QString &exceptMod) const {
    const bool isBethesda = game.loaderType == "CreationEngine";
    const QString base = isBethesda ? QStringLiteral("Data/") : QString();
    auto known = std::make_shared<QHash<QString, QString>>(); // File in lower case -> its state
    const GameModState state = loadState(game.id);
    if (const ProfileEntry *profile = state.findProfile(profileName)) {
        for (const ModEntry &mod : profile->mods) {
            for (const QString &file : mod.files) {
                const QString name = file.toLower();
                if (mod.id != exceptMod && (mod.enabled || !known->contains(name)))
                    known->insert(name, mod.enabled ? QStringLiteral("Active") : QStringLiteral("Inactive"));
            }
        }
    }
    QSet<QString> turnedOn;
    bool usesAsterisk = true;
    const QString list = isBethesda ? creationEnginePluginsTxt(game, &usesAsterisk) : QString();
    if (QStringList lines; !list.isEmpty() && QFileInfo::exists(list) && readPluginList(list, &lines, nullptr)) {
        for (const QString &line : std::as_const(lines)) {
            if (!usesAsterisk || line.startsWith('*'))
                turnedOn.insert(pluginOf(line));
        }
    }
    const GameEntry there = game;
    return [this, there, base, isBethesda, known, turnedOn](const QString &file) {
        const QString path = file.startsWith(base, Qt::CaseInsensitive) ? file : base + file, name = path.toLower();
        if (const auto found = known->constFind(name); found != known->cend())
            return *found;
        // Links are from whichever pack is in the game right now, so they say nothing about this one.
        const QFileInfo own(there.installPath + "/" + resolveCaseInsensitivePath(there.installPath, path));
        const QString plugin = name.section('/', 1);
        const bool mayBeOff = isBethesda && isPluginFile(plugin) && !plugin.contains('/');
        const QString now = !isSafeRelativePath(path) || !own.exists() || isOurLink(own) ? QStringLiteral("Missing")
                            : !mayBeOff || isStockMaster(plugin) || plugin.startsWith("cc") || turnedOn.contains(windows1252(plugin))
                                ? QStringLiteral("Active") : QStringLiteral("Inactive");
        known->insert(name, now);
        return now;
    };
}

QString Deployer::me3ProfilePath(const QString &gameId) const {
    return m_dataRoot + "/me3/" + gameId + ".me3";
}

QString Deployer::me3GameName(const GameEntry &game) {
    if (game.loaderType != "ME3")
        return {};
    static const QList<std::pair<QString, QString>> games = {
        {"eldenring.exe", "eldenring"}, {"nightreign.exe", "nightreign"}, {"sekiro.exe", "sekiro"},
        {"DarkSoulsIII.exe", "darksouls3"}, {"armoredcore6.exe", "armoredcore6"},
    };
    for (const auto &[exe, name] : games) {
        for (const QString &in : {QStringLiteral("Game/"), QString()}) {
            if (QFileInfo(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, in + exe)).isFile())
                return name;
        }
    }
    return {};
}

static bool isMe3(const ModEntry &m) {
    return QFileInfo(m.stagingPath + "/bin/me3").isFile() && QFileInfo(m.stagingPath + "/bin/win64/me3_mod_host.dll").isFile();
}

QString Deployer::me3Program(const ProfileEntry &pack) {
    for (const ModEntry &m : pack.mods) {
        if (m.enabled && isMe3(m))
            return m.stagingPath + "/bin/me3";
    }
    return {};
}

// A string for a TOML file.
static QString tomlString(const QString &s) {
    if (!s.contains('\'') && !s.contains('\n') && !s.contains('\r'))
        return "'" + s + "'";
    QString escaped = s;
    escaped.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n").replace("\r", "\\r");
    return "\"" + escaped + "\"";
}

// What me3 starts the game with: each mod's folder of game files (a "package"), and its DLLs ("natives"),
// in the order of the pack.
static bool writeMe3Profile(const QString &path, const QString &gameName, const QList<ModEntry> &mods, QString *error) {
    // The game's own folders, which a package holds; regulation.bin sits beside them.
    static const QSet<QString> gameFolders = {"action", "asset", "chr", "cutscene", "event", "expression", "font", "map", "material",
                                              "menu", "movie", "msg", "obj", "other", "param", "parts", "script", "sd", "sfx",
                                              "shader", "sound"};
    // Loaders of their own, which me3 takes the place of.
    static const QSet<QString> notNatives = {"dinput8.dll", "dxgi.dll", "winmm.dll", "version.dll", "d3d12.dll", "me3_mod_host.dll"};
    QString text = "profileVersion = \"v1\"\n\n[[supports]]\ngame = " + tomlString(gameName) + "\n";
    for (const ModEntry &mod : mods) {
        if (isMe3(mod))
            continue;
        QStringList packages, natives, files;
        QDirIterator it(mod.stagingPath, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext())
            files << QDir(mod.stagingPath).relativeFilePath(it.next());
        files.sort();
        for (const QString &file : std::as_const(files)) {
            const QStringList parts = file.split('/');
            const QString name = parts.last().toLower();
            if (parts.first().compare("modengine2", Qt::CaseInsensitive) == 0)
                continue;
            qsizetype at = -1;
            for (qsizetype i = 0; i + 1 < parts.size() && at < 0; ++i) {
                if (gameFolders.contains(parts[i].toLower()))
                    at = i;
            }
            if (at < 0 && name == "regulation.bin")
                at = parts.size() - 1;
            if (at >= 0) {
                const QString root = parts.mid(0, at).join('/');
                if (!packages.contains(root))
                    packages << root;
            } else if (name.endsWith(".dll") && !notNatives.contains(name)) {
                natives << file;
            }
        }
        const QString id = QString(mod.id).replace(QRegularExpression("[^A-Za-z0-9_.-]"), "-");
        for (qsizetype i = 0; i < packages.size(); ++i) {
            text += "\n[[packages]]\nid = " + tomlString(packages.size() == 1 ? id : id + "-" + QString::number(i + 1)) + "\npath = "
                    + tomlString(QDir::cleanPath(mod.stagingPath + "/" + packages[i])) + "\n";
        }
        for (const QString &dll : std::as_const(natives))
            text += "\n[[natives]]\npath = " + tomlString(QDir::cleanPath(mod.stagingPath + "/" + dll)) + "\n";
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(text.toUtf8()) < 0 || !out.commit()) {
        if (error)
            *error = Deployer::tr("Couldn't write the list of mods for me3: %1").arg(out.errorString());
        return false;
    }
    return true;
}

const ScriptExtender *Deployer::scriptExtenderFor(const GameEntry &game) {
    if (game.loaderType != "CreationEngine" || game.installPath.isEmpty())
        return nullptr;
    static const QList<std::pair<QString, ScriptExtender>> known = {
        {"FalloutNV.exe", {"xNVSE", "nvse_loader.exe", "FalloutNVLauncher.exe", "https://github.com/xNVSE/NVSE/releases/latest", "xNVSE"}},
        {"Fallout4.exe", {"F4SE", "f4se_loader.exe", "Fallout4Launcher.exe", "https://www.nexusmods.com/fallout4/mods/42147?tab=files", ""}},
        {"SkyrimSE.exe", {"SKSE64", "skse64_loader.exe", "SkyrimSELauncher.exe", "https://skse.silverlock.org/", ""}},
        {"TESV.exe", {"SKSE", "skse_loader.exe", "SkyrimLauncher.exe", "https://skse.silverlock.org/", ""}},
        {"Oblivion.exe", {"xOBSE", "obse_loader.exe", "OblivionLauncher.exe", "https://github.com/llde/xOBSE/releases/latest", ""}},
        {"Fallout3.exe", {"FOSE", "fose_loader.exe", "FalloutLauncher.exe", "https://fose.silverlock.org/", ""}},
        {"Starfield.exe", {"SFSE", "sfse_loader.exe", "", "https://sfse.silverlock.org/", ""}},
    };
    for (const auto &[exe, extender] : known) {
        if (QFileInfo(game.installPath + "/" + resolveCaseInsensitivePath(game.installPath, exe)).isFile())
            return &extender;
    }
    return nullptr;
}

// Mods with code of their own need a script extender, and only run when the game starts through it.
static QString extenderNotice(const GameEntry &game, const QStringList &files) {
    static const QRegularExpression needs("^data/(skse|f4se|sfse|nvse|fose|obse)/plugins/[^/]+\\.dll$", QRegularExpression::CaseInsensitiveOption);
    static const QHash<QString, QString> source = {{"SKSE", "skse.silverlock.org"}};
    QString name;
    for (const QString &file : files) {
        if (const auto match = needs.match(file); match.hasMatch())
            name = match.captured(1).toUpper();
    }
    if (name.isEmpty())
        return {};
    const QRegularExpression loader("^" + name + "[0-9]*_loader\\.exe$", QRegularExpression::CaseInsensitiveOption);
    const QStringList there = (files + QDir(game.installPath).entryList(QDir::Files | QDir::System)).filter(loader);
    // In the launcher's place, Steam's Play starts the game through it.
    if (const ScriptExtender *extender = Deployer::scriptExtenderFor(game);
        !there.isEmpty() && extender && !extender->launcher.isEmpty() && files.contains(extender->launcher, Qt::CaseInsensitive))
        return {};
    return there.isEmpty() ? Deployer::tr("Some of these mods need %1, which isn't in the game. Get it from %2 and add it here like any other mod.")
                                 .arg(name, source.value(name, QStringLiteral("nexusmods.com")))
                           : Deployer::tr("Some of these mods only work when the game starts through %1.").arg(there.first());
}

// A plugin whose masters aren't all there stops the game at the start, without saying why.
static QString mastersNotice(const GameEntry &game, const QStringList &files, const QMap<QString, QString> &plan) {
    if (game.loaderType != "CreationEngine")
        return {};
    const QDir data(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, "Data"));
    QSet<QString> there;
    for (const QString &name : data.entryList({"*.esm", "*.esp", "*.esl"}, QDir::Files | QDir::System))
        there.insert(windows1252(name).toLower());
    for (const QString &file : files)
        there.insert(windows1252(file.section('/', 1)).toLower());
    QStringList missing;
    for (const QString &file : files) {
        const QString name = file.section('/', 1);
        if (!file.startsWith("Data/", Qt::CaseInsensitive) || name.contains('/') || !isPluginFile(name.toLower()))
            continue;
        for (const QString &master : pluginMasters(plan.value(file))) {
            if (!there.contains(master.toLower()))
                missing << Deployer::tr("%1 needs %2").arg(name, Deployer::plainText(master, 80));
        }
    }
    if (missing.isEmpty())
        return {};
    const QStringList shown = missing.mid(0, 3);
    return Deployer::tr("The game may crash at the start, because a mod needs something that isn't there: %1. Add what is missing, or turn the mod off.")
        .arg(shown.join(", ") + (missing.size() > shown.size() ? " (+" + QString::number(missing.size() - shown.size()) + ")" : QString()));
}

// GDWeave stops without a word if this is missing.
static QString gdWeaveNotice(const GameEntry &game, const QStringList &files) {
    if (game.loaderType != "GDWeave" || game.protonPrefix.isEmpty() || !files.contains("winmm.dll", Qt::CaseInsensitive)
        || !QDir(game.protonPrefix + "/drive_c/Program Files/dotnet/shared/Microsoft.NETCore.App").entryList({"8.*"}, QDir::Dirs).isEmpty())
        return {};
    return Deployer::tr("GDWeave also needs .NET 8 from Microsoft inside the game's Proton folder. The app Protontricks can add it.");
}

// Cyberpunk 2077 leaves out a mod whose framework is missing, mostly without a word. What each
// one needs shows in its files.
static QString cyberpunkNotice(const GameEntry &game, const QList<ModEntry> &mods) {
    if (game.loaderType != "REDengine" || !isCyberpunk(game))
        return {};
    constexpr auto anyCase = QRegularExpression::CaseInsensitiveOption;
    struct Framework {
        QString name;
        QStringList files; // any one of them is it
        QRegularExpression needs;
    };
    static const QList<Framework> frameworks = {
        {"RED4ext", {"red4ext/RED4ext.dll"}, QRegularExpression("^red4ext/plugins/.+\\.dll$", anyCase)},
        {"redscript", {"engine/tools/scc.exe", "engine/tools/scc_lib.dll"}, QRegularExpression("^r6/scripts/.+\\.reds$", anyCase)},
        {"Cyber Engine Tweaks", {"bin/x64/version.dll", "bin/x64/plugins/cyber_engine_tweaks.asi"},
         QRegularExpression("^bin/x64/plugins/cyber_engine_tweaks/mods/.+", anyCase)},
        {"ArchiveXL", {"red4ext/plugins/ArchiveXL/ArchiveXL.dll"}, QRegularExpression("^(?!red4ext/plugins/archivexl/).+\\.xl$", anyCase)},
        {"TweakXL", {"red4ext/plugins/TweakXL/TweakXL.dll"}, QRegularExpression("^r6/tweaks/.+", anyCase)},
        {"REDmod", {"tools/redmod/bin/redMod.exe"}, QRegularExpression("^mods/[^/]+/info\\.json$", anyCase)},
    };
    QStringList missing;
    for (const Framework &framework : frameworks) {
        const auto isIt = [&](const QString &file) { return framework.files.contains(file, Qt::CaseInsensitive); };
        bool there = std::any_of(framework.files.cbegin(), framework.files.cend(), [&](const QString &file) {
            return QFileInfo::exists(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, file));
        });
        for (const ModEntry &mod : mods)
            there = there || std::any_of(mod.files.cbegin(), mod.files.cend(), isIt);
        for (const ModEntry &mod : mods) {
            const bool needs = std::any_of(mod.files.cbegin(), mod.files.cend(), [&](const QString &file) { return framework.needs.match(file).hasMatch(); });
            if (needs && !there)
                missing << Deployer::tr("%1 needs %2").arg(mod.name, framework.name);
        }
    }
    if (missing.isEmpty())
        return {};
    return Deployer::tr("Something that a mod needs isn't there: %1. Add what is missing, or turn the mod off.")
        .arg(missing.mid(0, 3).join(", ") + (missing.size() > 3 ? " (+" + QString::number(missing.size() - 3) + ")" : QString()));
}

// SMAPI leaves out a mod that misses another one, and says so only in its own window.
static QString smapiNotice(const GameEntry &game, const QList<ModEntry> &mods, const QStringList &files) {
    if (game.loaderType != "SMAPI")
        return {};
    if (!isSmapi(files) && !hasSmapi(game.installPath))
        return Deployer::tr("%1 needs SMAPI to load mods. Click 1-Click Mod Setup to add it.").arg(game.title);
    QSet<QString> there;
    for (const ModEntry &mod : mods) {
        for (const QString &id : mod.provides)
            there.insert(id.toLower());
    }
    if (QFileInfo(game.installPath + "/Mods").isDir()) {
        for (const SmapiMod &mod : smapiModsIn(game.installPath + "/Mods"))
            there.insert(mod.id.toLower());
    }
    QStringList missing;
    for (const ModEntry &mod : mods) {
        for (const QString &id : mod.dependencies) {
            if (!there.contains(id.toLower()))
                missing << Deployer::tr("%1 needs %2").arg(mod.name, id);
        }
    }
    if (missing.isEmpty())
        return {};
    return Deployer::tr("Something that a mod needs isn't there: %1. Add what is missing, or turn the mod off.")
        .arg(missing.mid(0, 3).join(", ") + (missing.size() > 3 ? " (+" + QString::number(missing.size() - 3) + ")" : QString()));
}

DeployResult Deployer::deployProfile(const GameEntry &game, const QString &profileName, bool autoPatchProton) const {
    DeployResult res;
    if (!QDir(game.installPath).exists()) {
        res.message = tr("Can't find the game's folder, %1. Connect its drive and try again.").arg(game.installPath);
        return res;
    }

    if (isRunning(game, &res.message))
        return res;
    const GameLock lock(*this, game.id);
    if (!lock.held(&res.message) || !canReadState(game.id, &res.message))
        return res;
    if (const GameModState known = loadState(game.id); !known.findProfile(profileName)) {
        res.message = tr("There is no pack called %1.").arg(profileName);
        return res;
    }

    // Always start from a clean slate so removed/disabled mods leave zero stale symlinks.
    const QStringList formerly = deployedOverrides(game);
    const DeployResult others = restoreOthers(game);
    if (!others.ok)
        return others;
    QStringList notices{others.notice};
    if (const QJsonObject last = readJsonObject(deploymentRecordPath(game.id));
        !last.isEmpty() && recordedFolder(game, last).isEmpty() && setAside(game.id)) {
        // The game was installed somewhere else since. What is there gets undone when it turns up.
        notices << tr("The mods were in %1 before, and that folder can't be found. Modbox keeps its original files in case it comes back.")
                       .arg(last.value("installPath").toString());
    }
    const DeployResult clean = restoreGame(game, game.modsBlocked);
    if (!clean.ok)
        return clean;
    notices << clean.notice;
    const auto finish = [&](bool ok, const QString &message) {
        res.ok = ok;
        res.message = message;
        for (const QString &notice : std::as_const(notices))
            res = addNotice(res, notice);
        return res;
    };

    GameModState state = loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile)
        return finish(false, tr("There is no pack called %1.").arg(profileName));

    state.activeProfile = profile->name;

    QString protonError, saveError;
    if (profile->isVanilla) {
        if (autoPatchProton && !game.protonPrefix.isEmpty())
            ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg", game.id, &protonError, formerly);
        state.deployedProfile = profile->name;
        state.deployedFingerprint = GameModState::profileFingerprint(*profile);
        saveState(state, &saveError);
        notices << protonError << saveError;
        return finish(true, tr("The original game is back. Your mods are still in Modbox."));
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
    if (game.modsBlocked && !enabledMods.isEmpty())
        return finish(false, antiCheatRefusal(game));

    if (const QString me3Game = me3GameName(game); !me3Game.isEmpty()) {
        QString error;
        if (!writeMe3Profile(me3ProfilePath(game.id), me3Game, enabledMods, &error))
            return finish(false, error);
    }

    // Plan everything before the game folder is touched: target -> staged file.
    QMap<QString, QString> plan;
    QStringList inModOrder; // What the game loads last wins
    TargetPaths targets(game.installPath);
    QJsonArray stagingArr;
    for (const ModEntry &mod : enabledMods) {
        if (!QDir(mod.stagingPath).exists())
            return finish(false, tr("The files of %1 are missing. Add the mod again, or turn it off.").arg(mod.name));
        stagingArr.append(toStored(mod.stagingPath));
        if (game.loaderType == "SMAPI" && !followGame(game.installPath, mod.stagingPath))
            return finish(false, tr("Couldn't copy %1.").arg("Stardew Valley.deps.json"));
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
            else
                inModOrder << target;
            plan.insert(target, mod.stagingPath + "/" + stagedFile);
        }
    }

    QSet<QString> backupSet, newFolders, checkedFolders;
    QJsonArray deployedArr, backupArr, foldersArr;
    QJsonObject settings, copies;
    for (auto planned = plan.cbegin(); planned != plan.cend(); ++planned) {
        deployedArr.append(planned.key());
        const QString inFolder = planned.key().section('/', 0, -2);
        if (!checkedFolders.contains(inFolder)) {
            checkedFolders.insert(inFolder);
            if (const QString link = leadsOutside(game.installPath, inFolder); !link.isEmpty())
                return finish(false, tr("A mod needs the folder %1, but in this game that is a link to somewhere else. Modbox left the game alone.").arg(link));
        }
        const QFileInfo existing(game.installPath + "/" + planned.key());
        if (existing.isDir())
            return finish(false, tr("A mod has a file where the game has a folder: %1").arg(planned.key()));
        // A link that isn't ours is the user's own file, so it is kept like any other.
        if ((existing.exists() || existing.isSymLink()) && !isOurLink(existing)) {
            backupSet.insert(planned.key());
            backupArr.append(planned.key());
        }
        if (game.loaderType == "SMAPI" && mustBeCopied(planned.key()))
            copies.insert(planned.key(), toStored(planned.value()));
        else if (isSettingsFile(planned.key()))
            settings.insert(planned.key(), toStored(planned.value()));
        for (QString folder = inFolder; !folder.isEmpty(); folder = folder.section('/', 0, -2)) {
            if (newFolders.contains(folder) || QFileInfo::exists(game.installPath + "/" + folder))
                break;
            newFolders.insert(folder);
            foldersArr.append(folder);
        }
    }

    QJsonObject record{
        {"gameId", game.id},
        {"title", game.title},
        {"installPath", QDir::cleanPath(QFileInfo(game.installPath).absoluteFilePath())},
        {"protonPrefix", game.protonPrefix},
        {"profile", profile->name},
        {"deployed", deployedArr},
        {"backups", backupArr},
        {"folders", foldersArr},
        {"staging", stagingArr},
        {"settings", settings},
        {"copies", copies},
        {"outside", QJsonArray()},
    };
    if (game.loaderType == "Lovely" && !game.protonPrefix.isEmpty()) {
        if (const QString problem = linkBalatroMods(game, plan.keys(), &record, &notices); !problem.isEmpty())
            return finish(false, problem);
    }
    const PluginsTxtPlan pluginsPlan = game.loaderType == "CreationEngine" ? planCreationEnginePlugins(game, inModOrder, plan) : PluginsTxtPlan{};
    if (!pluginsPlan.error.isEmpty())
        return finish(false, pluginsPlan.error + "\n" + tr("The game was left alone."));
    const LooseFilesPlan loosePlan = game.loaderType == "CreationEngine" ? planLooseFiles(game, inModOrder) : LooseFilesPlan{};
    if (!loosePlan.error.isEmpty())
        return finish(false, loosePlan.error + "\n" + tr("The game was left alone."));
    if (!loosePlan.record.isEmpty())
        record.insert("looseFiles", loosePlan.record);
    if (loosePlan.notice != pluginsPlan.notice)
        notices << loosePlan.notice;
    notices << pluginsPlan.notice << mastersNotice(game, inModOrder, plan) << extenderNotice(game, plan.keys()) << gdWeaveNotice(game, plan.keys()) << smapiNotice(game, enabledMods, plan.keys())
            << cyberpunkNotice(game, enabledMods);
    if (pluginsPlan.hasChanges) {
        record.insert("pluginsTxtPath", pluginsPlan.path);
        record.insert("pluginsTxtCreated", pluginsPlan.created);
        record.insert("pluginsTxtEntries", pluginsPlan.entries);
    }

    const Bg3Plan bg3Plan = game.loaderType == "BG3" ? planBg3(game, enabledMods, &record, &notices) : Bg3Plan{};
    if (!bg3Plan.error.isEmpty())
        return finish(false, bg3Plan.error + "\n" + tr("The game was left alone."));

    // The record goes first. If anything below is cut short, undeploy() knows what to take back.
    QString recordError;
    if (!writeJson(deploymentRecordPath(game.id), record, &recordError))
        return finish(false, recordError + "\n" + tr("The game was left alone."));

    QString failure;
    for (auto planned = plan.cbegin(); planned != plan.cend() && failure.isEmpty(); ++planned) {
        const QString targetAbs = game.installPath + "/" + planned.key();
        QDir().mkpath(QFileInfo(targetAbs).absolutePath());
        if (backupSet.contains(planned.key())) {
            if (!moveFile(targetAbs, backupRoot(game.id) + "/" + planned.key())) {
                failure = tr("Couldn't set the game's own %1 aside. Check that you can write in the game's folder.").arg(planned.key());
                break;
            }
            ++res.backupsCreated;
        } else if (QFileInfo(targetAbs).isSymLink()) {
            QFile::remove(targetAbs);
        }
        if (!(copies.contains(planned.key()) ? copyFile(planned.value(), targetAbs) : QFile::link(planned.value(), targetAbs)))
            failure = tr("Couldn't put %1 in the game. Check that you can write in the game's folder.").arg(planned.key());
    }
    for (const QJsonValue &v : record.value("outside").toArray()) {
        const QString path = v.toObject().value("path").toString(), target = v.toObject().value("target").toString();
        QDir().mkpath(QFileInfo(path).absolutePath());
        if (failure.isEmpty() && !QFileInfo(path).isSymLink() && !QFile::link(target, path))
            failure = tr("Couldn't put %1 in the game. Check that you can write in the game's folder.").arg(path);
    }
    if (failure.isEmpty() && applyCreationEnginePlugins(pluginsPlan, &failure) && !loosePlan.record.isEmpty()) {
        const QString path = loosePlan.record.value("path").toString();
        QDir().mkpath(QFileInfo(path).absolutePath());
        writePluginList(path, loosePlan.lines, &failure);
    }
    if (failure.isEmpty() && !bg3Plan.list.isEmpty()) {
        QDir().mkpath(QFileInfo(bg3Plan.listPath).absolutePath());
        if (!writeWhole(bg3Plan.listPath, bg3Plan.list))
            failure = tr("Couldn't update %1: %2").arg(QFileInfo(bg3Plan.listPath).fileName(), tr("Check that you can write there."));
    }
    if (failure.isEmpty())
        datePlugins(game, pluginsPlan, plan);
    if (!failure.isEmpty()) {
        const DeployResult undone = restoreGame(game, false);
        res.backupsCreated = 0;
        notices << undone.notice << (undone.ok ? QString() : undone.message);
        return finish(false, failure);
    }

    // Always keep launch wrapper up-to-date, and optionally patch/revert Proton prefix automatically.
    const ProtonReport proton = ProtonBridge::inspect(game, *profile, m_dataRoot);
    ProtonBridge::writeLaunchWrapper(proton.wrapperScriptPath, game, proton.effectiveOverrides);
    if (autoPatchProton && proton.prefixExists)
        ProtonBridge::patchUserReg(proton.userRegPath, game.id, proton.effectiveOverrides, &protonError, formerly);

    state.deployedProfile = profile->name;
    state.deployedFingerprint = GameModState::profileFingerprint(*profile);
    saveState(state, &saveError);
    notices << protonError << saveError;

    res.filesDeployed = plan.size() + record.value("outside").toArray().size();
    if (!me3GameName(game).isEmpty() && !enabledMods.isEmpty())
        return finish(true, tr("Your mods are ready. Play with Mods starts the game through me3 with them, offline; Steam's Play starts it as it came."));
    return finish(true, enabledMods.isEmpty() ? tr("No mods are turned on, so the game is as it was.") : tr("Mods are in the game."));
}
