#include "packsync.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <algorithm>

#include "gamediscovery.h"
#include "protonbridge.h"
#include "yaml.h"

namespace {

// A pack comes from a stranger, so everything in it has a ceiling.
constexpr qsizetype kMaxMods = 1000;
constexpr qint64 kMaxListBytes = 4 * 1024 * 1024;       // export.r2x or modbox-pack.json
constexpr qint64 kMaxCodeBytes = 64 * 1024 * 1024;      // A profile code as text
constexpr qint64 kMaxR2zBytes = 20 * 1000 * 1000;       // What r2modman accepts as a code
constexpr qint64 kMaxSettingBytes = 8 * 1024 * 1024;
constexpr qint64 kUnpackAllowance = 64 * 1024 * 1024;   // A pack may unpack to this much...
constexpr qint64 kMaxRatio = 50;                        // ...plus 50 times its own size
constexpr qint64 kMaxFiles = 200000;
constexpr qsizetype kMaxSettings = 3000;
constexpr qint64 kKeepFree = 1024LL * 1024 * 1024;

constexpr quint16 kSharePort = 47811; // Always the same one when it is free, so a firewall can allow it
constexpr int kMaxClients = 16;
constexpr int kMaxPerVisitor = 4;
constexpr int kRequestTimeoutMs = 15000;
constexpr int kStallTimeoutMs = 60000;
constexpr qint64 kChunk = 256 * 1024;

// Modbox installs UE4SS itself in place of this package, under the package's name. A list for other
// mod managers needs a version Thunderstore really has.
const QString kShimName = QStringLiteral("Thunderstore-unreal_shimloader");
const QString kShimVersion = QStringLiteral("1.1.7");

bool runBsdtar(const QStringList &args, const QString &workDir, QString *error) {
    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("LC_ALL", "C.UTF-8"); // File names are written as UTF-8 whatever the session's language
    proc.setProcessEnvironment(env);
    proc.setWorkingDirectory(workDir);
    proc.start("bsdtar", args);
    if (!proc.waitForStarted(5000) || !proc.waitForFinished(-1)
        || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (error)
            *error = PackSync::tr("Couldn't write the pack: %1").arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
        return false;
    }
    return true;
}

// Zips a folder. Names are listed without "./", which r2modman would not find, and links are
// followed, so big mods need no second copy on disk first.
bool zipFolder(const QString &folder, const QString &destZip, QString *error) {
    const QString partial = destZip + ".part";
    QDir().mkpath(QFileInfo(destZip).absolutePath());
    QFile::remove(partial);
    const QStringList names = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    if (!runBsdtar(QStringList{"--format", "zip", "-L", "-cf", partial, "--"} + names, folder, error)) {
        QFile::remove(partial);
        return false;
    }
    QFile::remove(destZip);
    if (!QFile::rename(partial, destZip)) {
        if (error)
            *error = PackSync::tr("Couldn't write the pack: %1").arg(destZip);
        return false;
    }
    return true;
}

// Unpacks an untrusted zip, stopping when it grows out of proportion, and drops everything that
// is not a plain file or folder.
bool unpack(const QString &zipPath, const QString &dest, QString *error) {
    QFile head(zipPath);
    if (!head.open(QIODevice::ReadOnly) || !head.read(2).startsWith("PK")) {
        if (error)
            *error = PackSync::tr("This isn't a mod pack Modbox can read.");
        return false;
    }
    const qint64 limit = kUnpackAllowance + kMaxRatio * head.size();
    const auto tooBig = [&] {
        qint64 bytes = 0, count = 0;
        QDirIterator it(dest, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            bytes += it.fileInfo().size();
            if (++count > kMaxFiles || bytes > limit)
                return true;
        }
        return QStorageInfo(dest).bytesAvailable() < kKeepFree;
    };

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("LC_ALL", "C.UTF-8");
    proc.setProcessEnvironment(env);
    proc.start("bsdtar", {"-xf", zipPath, "-C", dest});
    bool stopped = !proc.waitForStarted(5000);
    while (!stopped && !proc.waitForFinished(100) && proc.state() != QProcess::NotRunning) {
        if (tooBig()) {
            proc.kill();
            proc.waitForFinished();
            stopped = true;
        }
    }
    // Folders may come out read-only or unreadable, which would hide their size and protect links in them.
    QProcess::execute("chmod", {"-R", "u+rwX", dest});
    if (stopped || tooBig()) {
        if (error)
            *error = PackSync::tr("This pack unpacks to far more than it should, so Modbox stopped.");
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (error)
            *error = PackSync::tr("This pack is damaged and can't be unpacked.");
        return false;
    }

    QStringList unwanted;
    QDirIterator it(dest, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink() || (!info.isDir() && !info.isFile()))
            unwanted << info.filePath();
    }
    for (const QString &path : std::as_const(unwanted)) {
        if (!QFile::remove(path)) {
            if (error)
                *error = PackSync::tr("This pack is damaged and can't be unpacked.");
            return false;
        }
    }
    return true;
}

// Text from a pack is shown on screen, where "<img src=...>" would otherwise load a picture.
QString plain(const QString &text, int maxLength) {
    QString out;
    for (const QChar c : text) {
        if (c == '<' || c == '>')
            continue;
        out += c.isPrint() ? c : QChar(' ');
    }
    return out.simplified().left(maxLength);
}

bool isPackSettings(const ModEntry &mod) {
    return mod.id.startsWith(Deployer::packSettingsPrefix());
}

bool isSettingsFile(const QString &path) {
    static const QSet<QString> known = {"cfg", "ini", "toml", "json", "yml", "yaml", "xml", "txt", "conf", "properties", "csv"};
    return known.contains(QFileInfo(path).suffix().toLower());
}

// Where a settings file from a pack belongs in the game folder, or "" when it doesn't. Profiles of
// other mod managers only hold mod folders, so nothing outside those may land in a game.
QString settingsTarget(const GameEntry &game, const QString &packed) {
    const QString raw = QString(packed).replace('\\', '/');
    const QString rel = QDir::cleanPath(raw);
    if (raw.startsWith('/') || raw.contains(':') || raw.split('/').contains("..") || !rel.contains('/') || !isSettingsFile(rel))
        return {};
    const QString top = rel.section('/', 0, 0).toLower();
    if (top == "config")
        return "BepInEx/" + rel;
    if (top == "shimloader") {
        const QString paks = Deployer::findUnrealPaksDir(game.installPath);
        const QString win64 = Deployer::findUnrealWin64Dir(game.installPath);
        const QString rest = rel.section('/', 2);
        if (rest.isEmpty() || paks.isEmpty() || win64.isEmpty())
            return {};
        if (rel.startsWith("shimloader/cfg/", Qt::CaseInsensitive))
            return paks.chopped(QStringLiteral("/Content/Paks").size()) + "/Config/" + rest;
        if (rel.startsWith("shimloader/mod/", Qt::CaseInsensitive))
            return win64 + "/ue4ss/Mods/" + rest;
        return {};
    }
    static const QSet<QString> modFolders = {"bepinex", "userdata", "gdweave", "returnofmodding", "mods"};
    if (!modFolders.contains(top) || rel.startsWith("BepInEx/core/", Qt::CaseInsensitive))
        return {};
    static const QRegularExpression paperwork("/(manifest\\.json|(readme|changelog|license)[^/]*)$", QRegularExpression::CaseInsensitiveOption);
    const bool config = rel.startsWith("BepInEx/config/", Qt::CaseInsensitive);
    return !config && paperwork.match(rel).hasMatch() ? QString() : rel;
}

// The settings a pack should carry: what the mods wrote into the game folder, and what came with
// the pack this profile was made from. Path in the game folder -> file.
QMap<QString, QString> settingsOf(const GameEntry &game, const ProfileEntry &profile) {
    QMap<QString, QString> found;
    for (const ModEntry &m : profile.mods) {
        if (!isPackSettings(m) || !m.enabled)
            continue;
        QDirIterator it(m.stagingPath, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            found.insert(QDir(m.stagingPath).relativeFilePath(file), file);
        }
    }
    const QDir root(game.installPath);
    if (game.installPath.isEmpty())
        return found;
    for (const char *folder : {"BepInEx/config", "UserData", "GDWeave/configs", "mods"}) {
        const QString dir = root.filePath(Deployer::resolveCaseInsensitivePath(game.installPath, folder));
        QDirIterator it(dir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            const QFileInfo info = it.fileInfo();
            const QString rel = folder + file.mid(dir.size());
            if (found.contains(rel) || info.size() > kMaxSettingBytes || settingsTarget(game, rel).isEmpty())
                continue;
            if (info.isSymLink()) {
                // A default that came with a mod: the one in BepInEx/config may have been edited
                // since, the rest travels with the mod. Another profile's files stay out.
                const bool ours = std::any_of(profile.mods.cbegin(), profile.mods.cend(), [&](const ModEntry &m) {
                    return !m.stagingPath.isEmpty() && info.symLinkTarget().startsWith(m.stagingPath + "/");
                });
                if (!ours || qstrcmp(folder, "BepInEx/config") != 0)
                    continue;
            }
            found.insert(rel, file);
        }
    }
    return found;
}

// A list entry that names a Thunderstore version. False when the entry isn't one.
bool thunderstoreMod(const QString &fullName, const QString &version, const UnityBuild &build, const QString &baseUrl, PackMod *out) {
    StorePackage pkg;
    if (!PackSync::parseThunderstoreRef(fullName + "-" + version, &pkg.owner, &pkg.name, &pkg.latestVersion))
        return false;
    pkg.fullName = pkg.owner + "-" + pkg.name;
    pkg.source = QStringLiteral("thunderstore");
    pkg.downloadUrl = baseUrl + "/package/download/" + pkg.owner + "/" + pkg.name + "/" + pkg.latestVersion + "/";
    out->pkg = StoreClient::installable(pkg, build);
    out->mod.id = out->pkg.fullName;
    out->mod.name = out->pkg.name;
    return true;
}

bool readR2x(const QString &listPath, const UnityBuild &build, const QString &baseUrl, PackContents *out, QString *error) {
    const auto fail = [&] {
        if (error)
            *error = PackSync::tr("The mod list in this pack can't be read.");
        return false;
    };
    QFile file(listPath);
    if (file.size() > kMaxListBytes || !file.open(QIODevice::ReadOnly))
        return fail();
    bool ok = false;
    const QVariantMap root = parseYaml(QString::fromUtf8(file.readAll()), &ok).toMap();
    if (!ok || !root.contains("mods"))
        return fail();

    out->profileName = plain(root.value("profileName").toString(), 60);
    out->community = plain(root.value("community").toString(), 100);
    for (const QVariant &item : root.value("mods").toList()) {
        const QVariantMap entry = item.toMap();
        const QVariantMap number = entry.value(entry.contains("version") ? "version" : "versionNumber").toMap();
        const QString name = entry.value("name").toString();
        const QString version = number.value("major").toString() + "." + number.value("minor").toString() + "."
                                + number.value("patch").toString();
        PackMod mod;
        mod.mod.enabled = entry.value("enabled").toString().compare("false", Qt::CaseInsensitive) != 0;
        // "hexium" is a store of Gale's own; the same name on Thunderstore could be someone else's mod.
        const QString source = entry.value("source").toString();
        if ((source.isEmpty() || source == "thunderstore") && !number.contains("pre") && thunderstoreMod(name, version, build, baseUrl, &mod))
            out->mods.append(mod);
        else
            out->unavailable << plain(name, 100);
    }
    return true;
}

bool readModboxList(const QByteArray &json, const QString &bundleDir, const GameEntry &game, const QString &baseUrl,
                    PackContents *out, QString *error) {
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (!root.value("mods").isArray()) {
        if (error)
            *error = PackSync::tr("The mod list in this pack can't be read.");
        return false;
    }
    const QJsonObject from = root.value("game").toObject();
    out->profileName = plain(root.value("profile").toString(), 60);
    out->community = plain(from.value("thunderstoreSlug").toString(), 100);
    out->gameTitle = plain(from.value("title").toString(), 100);
    out->gameAppId = plain(from.value("appId").toString(), 20);
    for (const QJsonValue &v : root.value("dllOverrides").toArray()) {
        if (const QString normalized = ProtonBridge::normalizeOverride(v.toString()); !normalized.isEmpty())
            out->dllOverrides << normalized;
    }
    out->dllOverrides.removeDuplicates();
    out->dllOverrides = out->dllOverrides.mid(0, 64); // A real loader needs one or two

    QList<ModEntry> listed;
    for (const QJsonValue &v : root.value("mods").toArray())
        listed << ModEntry::fromJson(v.toObject());
    std::stable_sort(listed.begin(), listed.end(), [](const ModEntry &a, const ModEntry &b) { return a.priority < b.priority; });

    const UnityBuild build = GameDiscovery::inspectUnity(game.installPath);
    const StorePackage official = StoreClient::bepInExFor(build);
    for (const ModEntry &raw : std::as_const(listed)) {
        PackMod item;
        // Only these mean anything on another PC. Paths and file lists are worked out again here.
        item.mod.id = raw.id;
        item.mod.name = plain(raw.name, 100);
        item.mod.author = plain(raw.author, 100);
        item.mod.version = plain(raw.version, 40);
        item.mod.description = plain(raw.description, 500);
        item.mod.source = plain(raw.source, 20);
        item.mod.sourceRef = plain(raw.sourceRef, 300);
        item.mod.enabled = raw.enabled;
        for (const QString &dep : raw.dependencies.mid(0, 200))
            item.mod.dependencies << plain(dep, 200);

        const QString shownName = item.mod.name.isEmpty() ? plain(raw.id, 100) : item.mod.name;
        // The id names a folder inside the pack; one like "../../.ssh" would pull in the user's own files.
        if (raw.id.isEmpty() || raw.id.size() > 200 || raw.id != Deployer::sanitizeModId(raw.id) || isPackSettings(raw)) {
            out->unavailable << shownName;
            continue;
        }
        const QString bundled = bundleDir + "/staged/" + raw.id;
        if (!bundleDir.isEmpty() && QDir(bundled).exists() && !QDir(bundled).isEmpty()) {
            item.bundledDir = bundled;
            out->mods.append(item);
            continue;
        }
        if (raw.source == "url" && raw.id.compare(kShimName, Qt::CaseInsensitive) == 0) {
            thunderstoreMod(kShimName, kShimVersion, build, baseUrl, &item);
            out->mods.append(item);
        } else if (raw.source == "url" && !official.fullName.isEmpty() && raw.id == official.fullName) {
            item.pkg = official;
            out->mods.append(item);
        } else if (raw.source == "url" && raw.id == "LavaGang-MelonLoader" && build.isUnity) {
            item.pkg = StoreClient::melonLoaderFor(build);
            out->mods.append(item);
        } else if (raw.source == "thunderstore" && thunderstoreMod(raw.id, raw.version, build, baseUrl, &item)) {
            out->mods.append(item);
        } else {
            out->unavailable << shownName;
        }
    }
    return true;
}

// A free profile name: a shared pack never goes into a profile that is already there, and
// "Vanilla" and "Default" are Modbox's own.
QString newProfileName(const GameModState &state, const QString &wanted) {
    QString base = plain(wanted, 36).trimmed(); // Leaves room for a number within the 40 a name may have
    if (base.isEmpty() || base.compare("Vanilla", Qt::CaseInsensitive) == 0 || base.compare("Default", Qt::CaseInsensitive) == 0)
        base = QStringLiteral("Imported");
    QString name = base;
    for (int n = 2; !Deployer::isFreeName(state, name); ++n)
        name = base + " " + QString::number(n);
    return name;
}

bool sameContents(const QString &a, const QString &b) {
    return QFileInfo(a).size() == QFileInfo(b).size() && Deployer::sha256File(a) == Deployer::sha256File(b);
}

// What a mod ships and where its files went, by lower-case file name, so a pack with thousands of
// settings doesn't read through the mod's folder for each one.
struct ShippedFiles {
    QMultiHash<QString, QString> staged;
    QHash<QString, QString> placed;
    QString program; // Where its first .dll went
};

ShippedFiles shippedFiles(const ModEntry &mod) {
    ShippedFiles out;
    QDirIterator it(mod.stagingPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString file = it.next();
        if (const QString name = it.fileName().toLower(); out.staged.count(name) < 20)
            out.staged.insert(name, file);
    }
    for (const QString &file : mod.files) {
        if (const QString name = QFileInfo(file).fileName().toLower(); !out.placed.contains(name))
            out.placed.insert(name, file);
        if (out.program.isEmpty() && file.endsWith(".dll", Qt::CaseInsensitive))
            out.program = file;
    }
    return out;
}

// r2modman gives every mod its own folder and shares whatever lies in it. Modbox may have put that
// mod's files elsewhere, so this finds where the file goes here, or "" when it is just a copy of
// what the mod ships.
QString besideItsMod(const ProfileEntry &profile, QHash<QString, ShippedFiles> *known, const QString &target, const QString &file) {
    static const QRegularExpression inModFolder("^BepInEx/(?:plugins|patchers|monomod)/([^/]+)/(.+)$", QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = inModFolder.match(target);
    if (!m.hasMatch())
        return target;
    const auto mod = std::find_if(profile.mods.cbegin(), profile.mods.cend(),
                                  [&](const ModEntry &e) { return e.id.compare(m.captured(1), Qt::CaseInsensitive) == 0; });
    if (mod == profile.mods.cend())
        return target;
    if (!known->contains(mod->id))
        known->insert(mod->id, shippedFiles(*mod));
    const ShippedFiles &shipped = (*known)[mod->id];
    const QString name = QFileInfo(file).fileName().toLower();
    const QStringList copies = shipped.staged.values(name);
    if (std::any_of(copies.cbegin(), copies.cend(), [&](const QString &copy) { return sameContents(copy, file); }))
        return {};
    if (shipped.placed.contains(name))
        return shipped.placed.value(name);
    return shipped.program.isEmpty() ? target : QFileInfo(shipped.program).path() + "/" + m.captured(2);
}

// Only this home's own devices: a PC that sits directly on the internet must not serve the world.
bool isNearby(const QHostAddress &peer) {
    bool isV4 = false;
    const QHostAddress address(peer.toIPv4Address(&isV4));
    return isV4 && (address.isLoopback() || address.isPrivateUse() || address.isLinkLocal()
                    || address.isInSubnet(QHostAddress("100.64.0.0"), 10)); // Tailscale
}

} // namespace

PackSync::PackSync(QObject *parent) : QObject(parent) {
    connect(&m_server, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *socket = m_server.nextPendingConnection())
            serve(socket);
    });
}

PackSync::~PackSync() {
    stopLanShare();
}

bool PackSync::parseThunderstoreRef(const QString &ref, QString *owner, QString *name, QString *version) {
    // Package names have no dash, team names may: "F-tank-Some_Mod-1.2.3".
    static const QRegularExpression re("\\A([A-Za-z0-9_](?:[A-Za-z0-9_-]{0,126}[A-Za-z0-9_])?)-([A-Za-z0-9_]{1,128})-(\\d{1,9}\\.\\d{1,9}\\.\\d{1,9})\\z");
    const QRegularExpressionMatch m = re.match(ref);
    if (!m.hasMatch())
        return false;
    *owner = m.captured(1);
    *name = m.captured(2);
    *version = m.captured(3);
    return true;
}

QJsonObject PackSync::buildSnapshotJson(const GameEntry &game, const ProfileEntry &profile) {
    QJsonArray modsArr;
    for (const ModEntry &m : profile.mods) {
        if (isPackSettings(m))
            continue;
        QJsonObject obj = m.toJson();
        for (const char *local : {"stagingPath", "files", "conflicts"})
            obj.remove(local);
        // Nexus download links carry the account they were made for.
        if (m.source == "url" && m.sourceRef.contains("://"))
            obj["sourceRef"] = QUrl(m.sourceRef).adjusted(QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo).toString();
        modsArr.append(obj);
    }
    return {
        {"schemaVersion", 1},
        {"format", "modbox-snapshot"},
        {"exportedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {"game", QJsonObject{
            {"id", game.id},
            {"title", game.title},
            {"appId", game.appId},
            {"loaderType", game.loaderType},
            {"thunderstoreSlug", game.thunderstoreSlug},
            {"nexusDomain", game.nexusDomain},
        }},
        {"profile", profile.name},
        // Only the ones added by hand: the rest is worked out from the mods again on import.
        {"dllOverrides", QJsonArray::fromStringList(profile.dllOverrides)},
        {"mods", modsArr},
    };
}

bool PackSync::exportSnapshotJson(const GameEntry &game, const ProfileEntry &profile, const QString &destPath, QString *error) {
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QSaveFile out(destPath);
    out.setDirectWriteFallback(false);
    const QByteArray json = QJsonDocument(buildSnapshotJson(game, profile)).toJson(QJsonDocument::Indented);
    if (!out.open(QIODevice::WriteOnly) || out.write(json) != json.size() || !out.commit()) {
        if (error)
            *error = tr("Couldn't write the pack: %1").arg(out.errorString());
        return false;
    }
    return true;
}

bool PackSync::exportUniversalBundleZip(const GameEntry &game,
                                        const ProfileEntry &profile,
                                        const Deployer &deployer,
                                        const QString &destZipPath,
                                        QString *error) {
    QDir().mkpath(deployer.dataRoot());
    QTemporaryDir temp(deployer.dataRoot() + "/pack-XXXXXX");
    if (!temp.isValid()) {
        if (error)
            *error = tr("Couldn't write the pack: %1").arg(temp.errorString());
        return false;
    }
    if (!exportSnapshotJson(game, profile, temp.filePath("modbox-pack.json"), error))
        return false;

    // The files of every mod go along, so friends get the same pack even for mods that aren't on
    // Thunderstore or Nexus. Links are enough here: zipFolder() follows them.
    const auto link = [&](const QString &from, const QString &to) {
        const QString path = temp.filePath(to);
        if (QDir().mkpath(QFileInfo(path).absolutePath()) && QFile::link(from, path))
            return true;
        if (error)
            *error = tr("Couldn't write the pack: %1").arg(to);
        return false;
    };
    for (const ModEntry &m : profile.mods) {
        if (!isPackSettings(m) && !m.stagingPath.isEmpty() && QDir(m.stagingPath).exists()
            && !link(QDir(m.stagingPath).absolutePath(), "staged/" + m.id))
            return false;
    }
    const QMap<QString, QString> settings = settingsOf(game, profile);
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        if (!link(QFileInfo(it.value()).absoluteFilePath(), "settings/" + it.key()))
            return false;
    }
    return zipFolder(temp.path(), destZipPath, error);
}

bool PackSync::exportR2z(const GameEntry &game,
                         const ProfileEntry &profile,
                         const QString &destPath,
                         QStringList *leftOut,
                         QString *error) {
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (game.thunderstoreSlug.isEmpty())
        return fail(tr("%1 has no Thunderstore page, so a code can't carry its mods. Save a pack file instead.").arg(game.title));

    QString yaml = "profileName: " + quoteYaml(profile.name) + "\nmods:\n";
    int count = 0;
    QList<ModEntry> mods = profile.mods;
    std::stable_sort(mods.begin(), mods.end(), [](const ModEntry &a, const ModEntry &b) { return a.priority < b.priority; });
    for (const ModEntry &m : std::as_const(mods)) {
        if (isPackSettings(m))
            continue;
        QString owner, name, version;
        const bool shim = m.source == "url" && m.id.compare(kShimName, Qt::CaseInsensitive) == 0;
        if ((m.source != "thunderstore" && !shim)
            || !parseThunderstoreRef(m.id + "-" + (shim ? kShimVersion : m.version), &owner, &name, &version)) {
            if (leftOut)
                *leftOut << m.name;
            continue;
        }
        const QStringList number = version.split('.');
        yaml += "  - name: " + quoteYaml(owner + "-" + name) + "\n    version:\n      major: " + number[0]
                + "\n      minor: " + number[1] + "\n      patch: " + number[2]
                + "\n    enabled: " + (m.enabled ? "true" : "false") + "\n";
        ++count;
    }
    if (count == 0)
        return fail(tr("A code can only list mods from Thunderstore, and this pack has none. Save a pack file instead."));
    yaml += "community: " + quoteYaml(game.thunderstoreSlug) + "\n";

    QTemporaryDir temp;
    QFile list(temp.filePath("export.r2x"));
    const QByteArray text = yaml.toUtf8();
    if (!list.open(QIODevice::WriteOnly) || list.write(text) != text.size())
        return fail(tr("Couldn't write the pack: %1").arg(list.errorString()));
    list.close();

    const QMap<QString, QString> settings = settingsOf(game, profile);
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        // r2modman keeps BepInEx/config as config/ in its files, and everything else as it is.
        const bool config = it.key().startsWith("BepInEx/config/", Qt::CaseInsensitive);
        const QString to = temp.filePath(config ? it.key().mid(QStringLiteral("BepInEx/").size()) : it.key());
        if (!QDir().mkpath(QFileInfo(to).absolutePath()) || !QFile::link(QFileInfo(it.value()).absoluteFilePath(), to))
            return fail(tr("Couldn't write the pack: %1").arg(it.key()));
    }
    return zipFolder(temp.path(), destPath, error);
}

QByteArray PackSync::encodeR2ModmanPayload(const GameEntry &game, const ProfileEntry &profile, QStringList *leftOut, QString *error) {
    QTemporaryDir temp;
    QFile zip(temp.filePath("profile.r2z"));
    if (!exportR2z(game, profile, zip.fileName(), leftOut, error))
        return {};
    if (zip.size() > kMaxR2zBytes) {
        if (error)
            *error = tr("This pack's settings are too big for a code. Save a pack file instead.");
        return {};
    }
    if (!zip.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("Couldn't write the pack: %1").arg(zip.errorString());
        return {};
    }
    return QByteArray("#r2modman\n") + zip.readAll().toBase64();
}

bool PackSync::readPack(const GameEntry &game,
                        const QString &path,
                        const QString &workRoot,
                        PackContents *out,
                        QString *error,
                        const QString &thunderstoreUrl) {
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        return fail(tr("Can't open %1.").arg(path));
    *out = {};

    const auto unpackHere = [&](const QString &zip) {
        if (!unpack(zip, out->files->path(), error))
            return false;
        QFile list(out->files->filePath("modbox-pack.json"));
        const bool ownFormat = list.exists();
        if (ownFormat) {
            if (list.size() > kMaxListBytes || !list.open(QIODevice::ReadOnly))
                return fail(tr("The mod list in this pack can't be read."));
            if (!readModboxList(list.readAll(), out->files->path(), game, thunderstoreUrl, out, error))
                return false;
        } else if (!QFileInfo::exists(out->files->filePath("export.r2x"))) {
            return fail(tr("This isn't a mod pack Modbox can read."));
        } else if (!readR2x(out->files->filePath("export.r2x"), GameDiscovery::inspectUnity(game.installPath), thunderstoreUrl, out, error)) {
            return false;
        }
        // Everything next to an r2modman list is a setting; Modbox packs keep theirs in one folder.
        const QDir settings(ownFormat ? out->files->filePath("settings") : out->files->path());
        QDirIterator it(settings.path(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString found = it.next();
            const QString rel = settings.relativeFilePath(found);
            const QString target = it.fileInfo().size() > kMaxSettingBytes ? QString() : settingsTarget(game, rel);
            if (!target.isEmpty())
                if (out->settings.size() < kMaxSettings)
                    out->settings.insert(target, found);
                else
                    ++out->skippedFiles;
            else if (rel.contains('/') && !isSettingsFile(rel))
                ++out->skippedFiles;
        }
        return true;
    };

    const QByteArray head = file.peek(64).trimmed();
    if (head.startsWith('{')) {
        if (file.size() > kMaxListBytes)
            return fail(tr("The mod list in this pack can't be read."));
        if (!readModboxList(file.readAll(), {}, game, thunderstoreUrl, out, error))
            return false;
    } else {
        QDir().mkpath(workRoot);
        out->files = std::make_shared<QTemporaryDir>(workRoot + "/pack-XXXXXX");
        if (!out->files->isValid())
            return fail(tr("Can't open %1.").arg(out->files->path()));
        if (head.startsWith("#r2modman")) {
            if (file.size() > kMaxCodeBytes)
                return fail(tr("That profile code is damaged. Ask for a new one."));
            QByteArray text = file.readAll().trimmed().mid(QByteArray("#r2modman").size());
            text = text.simplified().replace(' ', "");
            const auto zip = QByteArray::fromBase64Encoding(text, QByteArray::AbortOnBase64DecodingErrors);
            QTemporaryDir decoded(workRoot + "/code-XXXXXX");
            QFile packed(decoded.filePath("code.r2z"));
            if (!zip || (*zip).isEmpty())
                return fail(tr("That profile code is damaged. Ask for a new one."));
            if (!packed.open(QIODevice::WriteOnly) || packed.write(*zip) != (*zip).size() || !packed.flush())
                return fail(tr("Can't open %1.").arg(packed.fileName()));
            if (!unpackHere(packed.fileName()))
                return false;
        } else if (!unpackHere(path)) {
            return false;
        }
    }

    if (out->mods.size() + out->unavailable.size() > kMaxMods)
        return fail(tr("This pack lists too many mods to be real."));
    // A mod listed twice: the later entry wins, as it would when installing them one by one.
    QSet<QString> seen;
    for (qsizetype i = out->mods.size() - 1; i >= 0; --i) {
        const QString key = out->mods[i].mod.id.toLower();
        if (seen.contains(key))
            out->mods.removeAt(i);
        seen.insert(key);
    }
    return true;
}

QString PackSync::refusal(const GameEntry &game,
                          const PackContents &pack,
                          const QString &dataRoot,
                          const QList<ThunderstoreCommunity> &communities) {
    if (game.modsBlocked)
        return tr("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your account banned.").arg(game.title);
    if (pack.mods.isEmpty() && pack.settings.isEmpty())
        return pack.unavailable.isEmpty() ? tr("There are no mods in this pack.")
                                          : tr("Modbox can't get any of the mods in this pack.");

    const bool sameApp = !game.appId.isEmpty() && game.appId == pack.gameAppId;
    const bool otherApp = !game.appId.isEmpty() && !pack.gameAppId.isEmpty() && !sameApp;
    const bool sameCommunity = !pack.community.isEmpty() && pack.community.compare(game.thunderstoreSlug, Qt::CaseInsensitive) == 0;
    if (!sameApp && !sameCommunity && (!pack.community.isEmpty() || otherApp)) {
        QString title = pack.gameTitle.isEmpty() ? pack.community : pack.gameTitle;
        for (const ThunderstoreCommunity &c : communities) {
            if (c.identifier.compare(pack.community, Qt::CaseInsensitive) == 0)
                title = c.name;
        }
        return tr("This pack is for %1, not %2.").arg(title, game.title);
    }

    QStringList listed;
    for (const PackMod &m : pack.mods) {
        const QString family = StoreClient::loaderFamily(m.mod.id);
        if (!family.isEmpty() && !StoreClient::isSupportedLoader(family))
            return tr("%1 mods need %2, which Modbox can't install yet.").arg(game.title, m.mod.name);
        if (family.isEmpty() && m.bundledDir.isEmpty() && m.pkg.source == "thunderstore")
            listed << m.mod.id;
    }
    if (listed.isEmpty() || sameApp || sameCommunity)
        return {};
    // r2modman doesn't say which game a code is for, so look the mods up in this game's catalog.
    if (game.thunderstoreSlug.isEmpty())
        return tr("%1 has no Thunderstore page, and these mods come from there.").arg(game.title);
    QFile catalog(dataRoot + "/cache/thunderstore-" + game.thunderstoreSlug + ".json");
    if (!catalog.open(QIODevice::ReadOnly))
        return {};
    const QByteArray known = catalog.readAll();
    const bool any = std::any_of(listed.cbegin(), listed.cend(), [&](const QString &id) {
        return known.contains('"' + id.toUtf8() + '"');
    });
    return any ? QString() : tr("None of these mods are for %1. Pick the game they belong to, then import again.").arg(game.title);
}

bool PackSync::installPack(const GameEntry &game,
                           const QString &wantedProfileName,
                           const PackContents &pack,
                           const Deployer &deployer,
                           PackInstall *out,
                           QString *error) {
    *out = {};
    const QString wanted = wantedProfileName.trimmed().isEmpty() ? pack.profileName : wantedProfileName;
    out->profileName = newProfileName(deployer.loadState(game.id), wanted);
    if (!deployer.createProfile(game.id, out->profileName, {}, error))
        return false;
    if (!pack.dllOverrides.isEmpty()) {
        GameModState state = deployer.loadState(game.id);
        state.findProfile(out->profileName)->dllOverrides = pack.dllOverrides;
        if (!deployer.saveState(state, error))
            return false;
    }
    for (const PackMod &m : pack.mods) {
        if (m.bundledDir.isEmpty()) {
            out->downloads << m;
        } else if (deployer.installFromPath(game, out->profileName, m.bundledDir, m.mod)
                   && (m.mod.enabled || deployer.setModEnabled(game.id, out->profileName, m.mod.id, false))) {
            ++out->installed;
        } else {
            out->failed << m.mod.name;
        }
    }
    return true;
}

bool PackSync::installDownloaded(const GameEntry &game,
                                 const QString &profileName,
                                 const PackMod &mod,
                                 const QString &archivePath,
                                 const Deployer &deployer,
                                 QString *error) {
    ModEntry hint;
    hint.id = mod.pkg.fullName;
    hint.name = mod.pkg.name;
    hint.author = mod.pkg.owner;
    hint.version = mod.pkg.latestVersion;
    hint.description = mod.pkg.description;
    hint.source = mod.pkg.source;
    hint.sourceRef = hint.id + "-" + hint.version;
    return deployer.installFromPath(game, profileName, archivePath, hint, nullptr, error)
           && (mod.mod.enabled || deployer.setModEnabled(game.id, profileName, hint.id, false, error));
}

int PackSync::finishPack(const GameEntry &game, const QString &profileName, const PackContents &pack, const Deployer &deployer) {
    GameModState state = deployer.loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile)
        return 0;

    int count = 0;
    if (!pack.settings.isEmpty()) {
        QTemporaryDir staged(pack.files->filePath("settings-XXXXXX"));
        QHash<QString, ShippedFiles> shipped;
        for (auto it = pack.settings.begin(); it != pack.settings.end(); ++it) {
            const QString target = besideItsMod(*profile, &shipped, it.key(), it.value());
            const QString path = staged.filePath(target);
            if (!target.isEmpty() && QDir().mkpath(QFileInfo(path).absolutePath()) && QFile::copy(it.value(), path)) {
                // Mods write their settings back, whatever the pack says about the file.
                QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
                ++count;
            }
        }
        ModEntry hint;
        hint.id = Deployer::packSettingsPrefix()
                  + QString::fromLatin1(QCryptographicHash::hash(profile->name.toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
        hint.name = tr("Pack settings");
        hint.description = tr("The mod settings that came with this pack.");
        hint.version = QStringLiteral("1");
        hint.source = QStringLiteral("local");
        if (count > 0 && !deployer.installFromPath(game, profileName, staged.path(), hint))
            count = 0;
        state = deployer.loadState(game.id);
        profile = state.findProfile(profileName);
    }

    // Downloads arrive after the mods the pack carried, so put everything back in the pack's order,
    // with its settings on top and anything added meanwhile in between.
    QHash<QString, qsizetype> place;
    for (const PackMod &m : pack.mods)
        place.insert(m.mod.id.toLower(), place.size());
    std::stable_sort(profile->mods.begin(), profile->mods.end(), [&](const ModEntry &a, const ModEntry &b) {
        const auto rank = [&](const ModEntry &m) {
            const qsizetype last = place.size() + (isPackSettings(m) ? 1 : 0);
            return std::make_pair(place.value(m.id.toLower(), last), m.priority);
        };
        return rank(a) < rank(b);
    });
    for (qsizetype i = 0; i < profile->mods.size(); ++i)
        profile->mods[i].priority = int(i + 1) * 10;
    deployer.saveState(state);
    return count;
}

QString PackSync::detectLanIpAddress() {
    // Prefer a real network card: VPNs, containers and virtual machines have addresses a friend's
    // PC can't reach.
    QString fallback;
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp) || !(iface.flags() & QNetworkInterface::IsRunning)
            || (iface.flags() & QNetworkInterface::IsLoopBack))
            continue;
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() != QAbstractSocket::IPv4Protocol || addr.isLoopback())
                continue;
            if (addr.isPrivateUse() && QFileInfo::exists("/sys/class/net/" + iface.name() + "/device"))
                return addr.toString();
            if (fallback.isEmpty())
                fallback = addr.toString();
        }
    }
    return fallback.isEmpty() ? QStringLiteral("127.0.0.1") : fallback;
}

bool PackSync::startLanShare(const QString &filePath, QString *urlOut, QString *error) {
    stopLanShare();
    if (!QFileInfo(filePath).isFile()) {
        if (error)
            *error = tr("Can't open %1.").arg(filePath);
        return false;
    }
    if (!m_server.listen(QHostAddress::AnyIPv4, kSharePort) && !m_server.listen(QHostAddress::AnyIPv4, 0)) {
        if (error)
            *error = tr("Couldn't start sharing: %1").arg(m_server.errorString());
        return false;
    }
    m_sharedFilePath = filePath;
    QUrl url;
    url.setScheme("http");
    url.setHost(detectLanIpAddress());
    url.setPort(m_server.serverPort());
    // The random part keeps others on the network from guessing the link.
    const QString secret = QString::number(QRandomGenerator::system()->generate64() >> 14, 36);
    url.setPath("/" + secret + "/" + QFileInfo(filePath).fileName());
    m_sharePath = url.path(QUrl::FullyEncoded).toLatin1();
    m_shareUrl = url.toString(QUrl::FullyEncoded);
    if (urlOut)
        *urlOut = m_shareUrl;
    emit lanShareChanged();
    return true;
}

void PackSync::stopLanShare() {
    m_server.close();
    for (QTcpSocket *socket : m_server.findChildren<QTcpSocket *>()) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    if (!m_shareUrl.isEmpty()) {
        m_shareUrl.clear();
        m_sharePath.clear();
        m_sharedFilePath.clear();
        emit lanShareChanged();
    }
}

void PackSync::serve(QTcpSocket *socket) {
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    const QList<QTcpSocket *> open = m_server.findChildren<QTcpSocket *>();
    const auto same = std::count_if(open.cbegin(), open.cend(), [&](const QTcpSocket *s) { return s->peerAddress() == socket->peerAddress(); });
    if (!isNearby(socket->peerAddress()) || open.size() > kMaxClients || same > kMaxPerVisitor) {
        socket->abort();
        return;
    }
    socket->setReadBufferSize(16 * 1024);
    // One clock per visitor: first for sending the request, then for every stall in the download.
    auto *clock = new QTimer(socket);
    clock->setSingleShot(true);
    connect(clock, &QTimer::timeout, socket, [socket] { socket->abort(); });
    clock->start(kRequestTimeoutMs);

    connect(socket, &QTcpSocket::readyRead, this, [this, socket, clock] {
        if (socket->property("answered").toBool()) {
            socket->readAll();
            return;
        }
        const QByteArray request = socket->peek(8 * 1024);
        if (!request.contains("\r\n\r\n") && request.size() < 8 * 1024)
            return;
        socket->setProperty("answered", true);
        const QList<QByteArray> words = request.left(request.indexOf("\r\n")).split(' ');
        const auto refuse = [&](const QByteArray &status) {
            socket->write("HTTP/1.1 " + status + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->disconnectFromHost();
        };
        if (words.size() != 3 || words[0] != "GET")
            return refuse("405 Method Not Allowed");
        auto *file = new QFile(m_sharedFilePath, socket);
        if (words[1] != m_sharePath || !file->open(QIODevice::ReadOnly))
            return refuse("404 Not Found");

        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nX-Content-Type-Options: nosniff\r\n"
                      "Content-Disposition: attachment\r\nContent-Length: "
                      + QByteArray::number(file->size()) + "\r\nConnection: close\r\n\r\n");
        // A piece at a time: a pack can be bigger than the memory there is.
        const auto sendMore = [this, socket, clock, file] {
            if (!file->isOpen())
                return;
            clock->start(kStallTimeoutMs);
            while (!file->atEnd() && socket->bytesToWrite() < 4 * kChunk) {
                if (socket->write(file->read(kChunk)) <= 0)
                    return socket->abort();
            }
            if (file->atEnd() && socket->bytesToWrite() == 0) {
                file->close();
                emit lanPeerDownloaded(QHostAddress(socket->peerAddress().toIPv4Address()).toString());
                socket->disconnectFromHost();
            }
        };
        connect(socket, &QTcpSocket::bytesWritten, this, sendMore);
        sendMore();
    });
}
