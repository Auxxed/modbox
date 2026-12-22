#include "savegames.h"

#include "deployer.h"
#include "gamediscovery.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>

#include <algorithm>
#include <unistd.h>

namespace {

constexpr int kMaxFiles = 20000; // A folder with more is no save folder

struct SavedFile {
    QString rel;
    qint64 size = 0;
    qint64 mtime = 0; // Milliseconds
    bool operator==(const SavedFile &o) const { return rel == o.rel && size == o.size && mtime == o.mtime; }
};

bool skipped(const QString &rel, const QStringList &skip) {
    for (const QString &part : rel.split('/')) {
        for (const QString &pattern : skip) {
            const QRegularExpression re(QRegularExpression::wildcardToRegularExpression(pattern),
                                        QRegularExpression::CaseInsensitiveOption);
            if (re.match(part).hasMatch())
                return true;
        }
    }
    return false;
}

// The files in a save folder, by their place in it. Links are neither listed nor followed: Balatro
// keeps a link to its mods in its save folder.
bool scan(const SaveFolder &folder, QList<SavedFile> *out) {
    const QDir root(folder.path);
    QDirIterator it(folder.path, QDir::Files | QDir::Hidden | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo info(it.next());
        if (info.isSymLink())
            continue;
        const QString rel = root.relativeFilePath(info.filePath());
        if (rel.startsWith("..") || skipped(rel, folder.skip))
            continue;
        if (out->size() >= kMaxFiles)
            return false;
        out->append({rel, info.size(), info.lastModified().toMSecsSinceEpoch()});
    }
    std::sort(out->begin(), out->end(), [](const SavedFile &a, const SavedFile &b) { return a.rel < b.rel; });
    return true;
}

bool safeRel(const QString &rel) {
    if (rel.isEmpty() || rel.startsWith('/') || rel.contains('\\') || rel.contains(QChar(0)))
        return false;
    const QStringList parts = rel.split('/');
    return std::none_of(parts.cbegin(), parts.cend(), [](const QString &p) { return p.isEmpty() || p == "." || p == ".."; });
}

bool copyKeepingTime(const QString &from, const QString &to, qint64 mtime) {
    QFile::remove(to);
    if (!QFile::copy(from, to))
        return false;
    QFile::setPermissions(to, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QFile f(to);
    if (f.open(QIODevice::ReadWrite)) {
        f.setFileTime(QDateTime::fromMSecsSinceEpoch(mtime), QFileDevice::FileModificationTime);
    }
    return true;
}

QJsonObject readJson(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 64 * 1024 * 1024)
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// What a copy holds of each folder: key -> files.
QHash<QString, QList<SavedFile>> filesOf(const QJsonObject &manifest, QHash<QString, QString> *dirs = nullptr) {
    QHash<QString, QList<SavedFile>> out;
    for (const QJsonValue &v : manifest.value("folders").toArray()) {
        const QJsonObject f = v.toObject();
        QList<SavedFile> files;
        for (const QJsonValue &fv : f.value("files").toArray()) {
            const QJsonObject o = fv.toObject();
            files.append({o.value("p").toString(), o.value("s").toInteger(), o.value("m").toInteger()});
        }
        out.insert(f.value("key").toString(), files);
        if (dirs)
            dirs->insert(f.value("key").toString(), f.value("dir").toString());
    }
    return out;
}

// Where a save folder is, leaving out what may move: the Steam library or the Proton prefix above it.
// In Steam Cloud's copy, what stays says whose account it is.
QString place(const QString &path) {
    for (const char *mark : {"/userdata/", "/drive_c/"}) {
        if (const qsizetype at = path.lastIndexOf(QLatin1String(mark)); at >= 0)
            return path.mid(at);
    }
    return path;
}

// Which folder each one of a copy goes back to: key in the copy -> folder now. A key only counts
// folders in the order they were found, so another account or an older Documents folder shifts it.
QHash<QString, SaveFolder> matching(const QJsonObject &manifest, const QList<SaveFolder> &folders) {
    QHash<QString, SaveFolder> out;
    QSet<QString> taken;
    const auto pass = [&](const auto &same) {
        for (const QJsonValue &v : manifest.value("folders").toArray()) {
            const QString key = v.toObject().value("key").toString(), path = v.toObject().value("path").toString();
            for (const SaveFolder &f : folders) {
                if (!out.contains(key) && !taken.contains(f.path) && same(key, path, f)) {
                    out.insert(key, f);
                    taken.insert(f.path);
                }
            }
        }
    };
    pass([](const QString &, const QString &path, const SaveFolder &f) { return f.path == path; });
    pass([](const QString &, const QString &path, const SaveFolder &f) { return place(f.path) == place(path); });
    // Moved altogether. Never for Steam Cloud, where the next folder is another person's.
    pass([](const QString &key, const QString &, const SaveFolder &f) { return f.key == key && !key.startsWith("cloud"); });
    return out;
}

} // namespace

QVariantMap SaveBackup::toVariantMap() const {
    return {{"id", id}, {"when", when}, {"pack", pack}, {"reason", reason}, {"files", files}, {"bytes", bytes}};
}

SaveGames::SaveGames(const QString &root) : m_root(root) {}

QString SaveGames::folder(const QString &gameId) const {
    return m_root + "/" + Deployer::sanitizeModId(gameId);
}

QList<SaveFolder> SaveGames::locate(const GameEntry &game, const QString &steamRoot) {
    QList<SaveFolder> found;
    QSet<QString> seen;
    const auto add = [&](const QString &key, const QString &label, const QString &path, const QStringList &skip) {
        const QFileInfo info(path);
        if (path.isEmpty() || !info.isDir() || seen.contains(info.canonicalFilePath()))
            return;
        seen.insert(info.canonicalFilePath());
        QString k = key;
        for (int n = 2; std::any_of(found.cbegin(), found.cend(), [&](const SaveFolder &f) { return f.key == k; }); ++n)
            k = key + "-" + QString::number(n);
        found.append({k, label, info.absoluteFilePath(), skip});
    };
    // In the Proton prefix, where Windows keeps a user's files.
    const auto user = [&](const QString &rel) -> QString {
        if (game.protonPrefix.isEmpty())
            return {};
        return game.protonPrefix + "/" + Deployer::resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/" + rel);
    };
    const QString saves = tr("Saves");
    const QStringList noLogs = {"*.log", "*.log.*", "*.tmp", "*.dmp", "Logs", "Crashes", "CrashDumps"};
    const auto has = [&](const QString &rel) {
        return QFileInfo(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, rel)).isFile();
    };
    const QString appId = game.appId;

    if (const QString myGames = Deployer::myGamesFolder(game); !myGames.isEmpty()) {
        for (const QString &documents : {QStringLiteral("Documents"), QStringLiteral("My Documents")})
            add("saves", saves, user(documents + "/My Games/" + myGames + "/Saves"), noLogs);
    }
    if (appId == "413150" || game.loaderType == "SMAPI") {
        const QString config = qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + "/.config");
        add("saves", saves, game.protonPrefix.isEmpty() ? config + "/StardewValley/Saves" : user("AppData/Roaming/StardewValley/Saves"), noLogs);
    }
    // FromSoftware games keep one save file per Steam account.
    static const QList<std::tuple<QString, QString, QString>> fromSoftware = {
        {"1245620", "eldenring.exe", "EldenRing"}, {"2622380", "nightreign.exe", "Nightreign"},
        {"814380", "sekiro.exe", "Sekiro"}, {"374320", "DarkSoulsIII.exe", "DarkSoulsIII"},
        {"1888160", "armoredcore6.exe", "ArmoredCore6"},
    };
    for (const auto &[id, exe, folder] : fromSoftware) {
        if (appId == id || has("Game/" + exe) || has(exe))
            add("saves", saves, user("AppData/Roaming/" + folder), noLogs);
    }
    if (appId == "1091500" || game.loaderType == "REDengine")
        add("saves", saves, user("Saved Games/CD Projekt Red/Cyberpunk 2077"), noLogs);
    if (appId == "1086940")
        add("saves", saves, user("AppData/Local/Larian Studios/Baldur's Gate 3/PlayerProfiles/Public/Savegames"), noLogs);
    if (appId == "1145350")
        add("saves", saves, user("Saved Games/Hades II"), noLogs);
    if (appId == "1145360")
        add("saves", saves, user("Documents/Saved Games/Hades"), noLogs);
    if (appId == "2379780") // Its mods and their logs are in the same folder
        add("saves", saves, user("AppData/Roaming/Balatro"), noLogs + QStringList{"Mods", "lovely", "dump"});

    const bool known = std::any_of(found.cbegin(), found.cend(), [](const SaveFolder &f) { return f.key == "saves"; });
    if (!known) {
        // Unity keeps a game's own files in a folder named after its maker and itself.
        if (const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath); unity.isUnity) {
            const QString data = QFileInfo(unity.executable).completeBaseName() + "_Data";
            QFile info(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, data + "/app.info"));
            if (info.open(QIODevice::ReadOnly) && info.size() < 4096) {
                const QStringList lines = QString::fromUtf8(info.readAll()).split('\n');
                const QString maker = lines.value(0).trimmed(), name = lines.value(1).trimmed();
                if (!maker.isEmpty() && !name.isEmpty() && !maker.contains('/') && !name.contains('/') && !maker.startsWith('.') && !name.startsWith('.')) {
                    const QString config = qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + "/.config");
                    add("saves", saves, unity.nativeLinux ? config + "/unity3d/" + maker + "/" + name : user("AppData/LocalLow/" + maker + "/" + name),
                        noLogs + QStringList{"Player.log", "Player-prev.log", "Unity", "BepInEx", "MelonLoader", "Analytics"});
                }
            }
        }
        // Unreal games, in a folder named after the game's own folder.
        if (const QString paks = Deployer::findUnrealPaksDir(game.installPath); !paks.isEmpty())
            add("saves", saves, user("AppData/Local/" + paks.section('/', 0, 0) + "/Saved/SaveGames"), noLogs);
    }

    // What Steam keeps in the cloud for the game, as it is on this PC.
    if (!appId.isEmpty() && game.source == "Steam" && !steamRoot.isEmpty()) {
        const QDir users(steamRoot + "/userdata");
        for (const QString &account : users.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString remote = users.filePath(account + "/" + appId + "/remote");
            if (QDir(remote).exists() && !QDir(remote).isEmpty())
                add("cloud", tr("Steam Cloud"), remote, noLogs);
        }
    }
    return found;
}

SaveGames::Result SaveGames::backUp(const GameEntry &game, const QString &steamRoot, const QString &reason, const QString &pack,
                                    SaveBackup *made, QString *error, const QString &spare) const {
    const auto fail = [&](const QString &why) {
        if (error)
            *error = why;
        return Result::Failed;
    };
    const QList<SaveFolder> folders = locate(game, steamRoot);
    QList<QList<SavedFile>> now;
    int total = 0;
    for (const SaveFolder &f : folders) {
        QList<SavedFile> files;
        if (!scan(f, &files))
            return fail(tr("%1 has more than %2 files: Modbox doesn't copy that.").arg(f.path).arg(kMaxFiles));
        total += files.size();
        now.append(files);
    }
    if (total == 0)
        return Result::NothingFound;

    const QString gameDir = folder(game.id);
    QDir().mkpath(gameDir);
    for (const QString &part : QDir(gameDir).entryList({"*.part"}, QDir::Dirs | QDir::NoDotAndDotDot))
        QDir(gameDir + "/" + part).removeRecursively(); // From a copy that was cut short

    // The newest copy: what is the same is linked to it, and if all is, nothing is made.
    const QList<SaveBackup> before = list(game.id);
    QHash<QString, QString> lastDirs;
    QHash<QString, QList<SavedFile>> last;
    QString lastPath;
    if (!before.isEmpty()) {
        lastPath = gameDir + "/" + before.first().id;
        last = filesOf(readJson(lastPath + "/backup.json"), &lastDirs);
        bool same = last.size() == folders.size();
        for (int i = 0; same && i < folders.size(); ++i)
            same = last.value(folders[i].key) == now[i];
        if (same) {
            if (made)
                *made = before.first();
            return Result::Unchanged;
        }
    }

    QString id = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    for (int n = 2; QFileInfo::exists(gameDir + "/" + id) || QFileInfo::exists(gameDir + "/" + id + ".part"); ++n)
        id = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + "-" + QString::number(n);
    const QString part = gameDir + "/" + id + ".part";
    if (!QDir().mkpath(part))
        return fail(tr("Couldn't make a folder for the copy in %1.").arg(gameDir));
    const auto cleanUp = qScopeGuard([&] { QDir(part).removeRecursively(); });

    QJsonArray foldersJson;
    qint64 bytes = 0, added = 0;
    for (int i = 0; i < folders.size(); ++i) {
        const SaveFolder &f = folders[i];
        const QString dir = QString::number(i);
        QHash<QString, SavedFile> previous;
        for (const SavedFile &p : last.value(f.key))
            previous.insert(p.rel, p);
        QJsonArray filesJson;
        for (const SavedFile &file : now[i]) {
            const QString to = part + "/" + dir + "/" + file.rel;
            QDir().mkpath(QFileInfo(to).absolutePath());
            bool linked = false;
            if (previous.contains(file.rel) && previous.value(file.rel) == file) {
                const QString from = lastPath + "/" + lastDirs.value(f.key) + "/" + file.rel;
                linked = ::link(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
            }
            if (!linked) {
                added += file.size;
                if (added > kMaxNewBytes)
                    return fail(tr("The saves of %1 take more than %2 GB: Modbox doesn't copy that much at once.").arg(game.title).arg(kMaxNewBytes >> 30));
                if (!copyKeepingTime(f.path + "/" + file.rel, to, file.mtime))
                    return fail(tr("Couldn't copy %1. Is the disk full?").arg(f.path + "/" + file.rel));
            }
            bytes += file.size;
            filesJson.append(QJsonObject{{"p", file.rel}, {"s", file.size}, {"m", file.mtime}});
        }
        foldersJson.append(QJsonObject{{"key", f.key}, {"label", f.label}, {"path", f.path}, {"dir", dir}, {"files", filesJson}});
    }

    const QDateTime when = QDateTime::currentDateTime();
    QSaveFile manifest(part + "/backup.json");
    if (!manifest.open(QIODevice::WriteOnly))
        return fail(tr("Couldn't write the copy's list of files."));
    manifest.write(QJsonDocument(QJsonObject{{"when", when.toString(Qt::ISODateWithMs)}, {"pack", pack}, {"reason", reason},
                                             {"files", total}, {"bytes", bytes}, {"folders", foldersJson}})
                       .toJson(QJsonDocument::Compact));
    if (!manifest.commit() || !QDir().rename(part, gameDir + "/" + id))
        return fail(tr("Couldn't finish the copy in %1.").arg(gameDir));
    if (made)
        *made = {id, when, pack, reason, total, bytes};
    prune(game.id, spare);
    return Result::Made;
}

QList<SaveBackup> SaveGames::list(const QString &gameId) const {
    QList<SaveBackup> out;
    const QDir dir(folder(gameId));
    for (const QString &id : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed)) {
        if (id.endsWith(".part"))
            continue;
        const QJsonObject m = readJson(dir.filePath(id + "/backup.json"));
        if (m.isEmpty())
            continue;
        out.append({id, QDateTime::fromString(m.value("when").toString(), Qt::ISODateWithMs), m.value("pack").toString(),
                    m.value("reason").toString(), m.value("files").toInt(), m.value("bytes").toInteger()});
    }
    std::stable_sort(out.begin(), out.end(), [](const SaveBackup &a, const SaveBackup &b) { return a.when > b.when; });
    return out;
}

void SaveGames::prune(const QString &gameId, const QString &spare) const {
    QSet<QString> packsKept;
    int byHand = 0, automatic = 0;
    for (const SaveBackup &copy : list(gameId)) {
        const bool newestOfPack = !packsKept.contains(copy.pack);
        packsKept.insert(copy.pack);
        // Playing often must not push out a copy the player made on purpose.
        const int newer = copy.reason == "hand" ? byHand++ : automatic++;
        if (newer >= kKeep && !newestOfPack && copy.id != spare)
            QDir(folder(gameId) + "/" + copy.id).removeRecursively(); // Files the newer copies link to stay
    }
}

bool SaveGames::restore(const GameEntry &game, const QString &steamRoot, const QString &id, const QString &pack, QString *error) const {
    const auto fail = [&](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    const QString from = folder(game.id) + "/" + id;
    if (id.isEmpty() || id.contains('/') || id.startsWith('.'))
        return fail(tr("There is no such copy."));
    QHash<QString, QString> dirs;
    const QJsonObject manifest = readJson(from + "/backup.json");
    const QHash<QString, QList<SavedFile>> saved = filesOf(manifest, &dirs);
    if (saved.isEmpty())
        return fail(tr("There is no such copy."));

    const QHash<QString, SaveFolder> now = matching(manifest, locate(game, steamRoot));
    for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
        if (!now.contains(it.key()))
            return fail(tr("Modbox can't find where %1 keeps these saves now. Start the game once, quit it, and try again.").arg(game.title));
        for (const SavedFile &f : it.value()) {
            if (!safeRel(f.rel) || !QFileInfo(from + "/" + dirs.value(it.key()) + "/" + f.rel).isFile())
                return fail(tr("This copy is damaged: %1 is missing.").arg(f.rel));
        }
    }

    // What is there now is kept too, in case this was the wrong copy.
    QString why;
    if (backUp(game, steamRoot, "restore", pack, nullptr, &why, id) == Result::Failed)
        return fail(why);

    // Every file is brought next to its place first, so a full disk or a copy that can't be read
    // leaves the saves as they were.
    struct Incoming {
        QString temp, to, rel;
    };
    QList<Incoming> incoming;
    QStringList madeSince; // Files that copy doesn't have
    auto dropIncoming = qScopeGuard([&] {
        for (const Incoming &f : std::as_const(incoming))
            QFile::remove(f.temp);
    });
    for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
        const SaveFolder target = now.value(it.key());
        const QString root = QFileInfo(target.path).canonicalFilePath();
        QSet<QString> keep;
        for (const SavedFile &f : it.value())
            keep.insert(f.rel);
        QList<SavedFile> current;
        scan(target, &current);
        for (const SavedFile &f : std::as_const(current)) {
            if (!keep.contains(f.rel))
                madeSince << target.path + "/" + f.rel;
        }
        for (const SavedFile &f : it.value()) {
            const QString to = target.path + "/" + f.rel;
            const QString parent = QFileInfo(to).absolutePath();
            QDir().mkpath(parent);
            const QString realParent = QFileInfo(parent).canonicalFilePath();
            if (QFileInfo(to).isSymLink() || !(realParent == root || realParent.startsWith(root + "/")))
                continue; // Never through a link out of the folder
            incoming.append({to + ".modbox-part", to, f.rel});
            if (!copyKeepingTime(from + "/" + dirs.value(it.key()) + "/" + f.rel, incoming.last().temp, f.mtime))
                return fail(tr("Couldn't read or copy %1. Is the disk full? Your saves are as they were.").arg(f.rel));
        }
    }
    dropIncoming.dismiss();
    for (const Incoming &f : std::as_const(incoming)) {
        // In one step, so there is never a moment without that save.
        if (::rename(QFile::encodeName(f.temp).constData(), QFile::encodeName(f.to).constData()) != 0)
            return fail(tr("Couldn't put back %1.").arg(f.rel));
    }
    for (const QString &file : std::as_const(madeSince)) {
        QFile::remove(file);
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
            if (const QString top = now.value(it.key()).path; file.startsWith(top + "/"))
                Deployer::removeEmptyParents(file, top);
        }
    }
    return true;
}
