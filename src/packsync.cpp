#include "packsync.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "configeditor.h"
#include "protonbridge.h"

namespace {

bool createZipFromDir(const QString &srcDir, const QString &destZip, QString *error) {
    QDir().mkpath(QFileInfo(destZip).absolutePath());
    QFile::remove(destZip);

    auto runZipTool = [&](const QString &tool, const QStringList &args, QString *errOut) {
        QProcess proc;
        proc.setWorkingDirectory(srcDir);
        proc.start(tool, args);
        if (!proc.waitForStarted(5000) || !proc.waitForFinished(120000))
            return false;
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
            if (errOut)
                *errOut = QString::fromUtf8(proc.readAllStandardError()).trimmed();
            return false;
        }
        return QFileInfo::exists(destZip);
    };

    QString lastErr;
    // bsdtar (Linux/macOS), zip (Ubuntu/Debian/macOS), and tar -a (Windows 10/11 & macOS).
    if (!QStandardPaths::findExecutable("bsdtar").isEmpty()
        && runZipTool("bsdtar", {"-a", "-cf", destZip, "."}, &lastErr)) {
        return true;
    }
    if (!QStandardPaths::findExecutable("zip").isEmpty()
        && runZipTool("zip", {"-rq", destZip, "."}, &lastErr)) {
        return true;
    }
    if (!QStandardPaths::findExecutable("tar").isEmpty()
        && runZipTool("tar", {"-a", "-cf", destZip, "."}, &lastErr)) {
        return true;
    }
    if (error)
        *error = QStringLiteral("Failed to build ZIP bundle: ") + lastErr;
    return false;
}

bool copyFilesToDir(const QString &srcDir, const QString &dstDir) {
    QDir src(srcDir);
    if (!src.exists())
        return false;
    QDir().mkpath(dstDir);
    QDirIterator it(srcDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString f = it.next();
        const QString rel = src.relativeFilePath(f);
        const QString target = dstDir + "/" + rel;
        QDir().mkpath(QFileInfo(target).absolutePath());
        QFile::remove(target);
        if (!QFile::copy(f, target))
            return false;
    }
    return true;
}

} // namespace

PackSync::PackSync(QObject *parent) : QObject(parent) {
    connect(&m_server, &QTcpServer::newConnection, this, [this]() {
        while (QTcpSocket *sock = m_server.nextPendingConnection()) {
            connect(sock, &QTcpSocket::readyRead, sock, [this, sock]() {
                const QByteArray req = sock->readAll();
                if (!req.startsWith("GET ")) {
                    sock->write("HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\n\r\n");
                    sock->disconnectFromHost();
                    return;
                }
                QFile f(m_sharedFilePath);
                if (!f.open(QIODevice::ReadOnly)) {
                    sock->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                    sock->disconnectFromHost();
                    return;
                }
                const QByteArray data = f.readAll();
                const QString fileName = QFileInfo(m_sharedFilePath).fileName();
                QByteArray header;
                header += "HTTP/1.1 200 OK\r\n";
                header += "Content-Type: application/octet-stream\r\n";
                header += "Content-Disposition: attachment; filename=\"" + fileName.toUtf8() + "\"\r\n";
                header += "Content-Length: " + QByteArray::number(data.size()) + "\r\n";
                header += "Connection: close\r\n\r\n";
                sock->write(header);
                sock->write(data);
                sock->disconnectFromHost();
                emit lanPeerDownloaded(sock->peerAddress().toString());
            });
            connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });
}

PackSync::~PackSync() {
    stopLanShare();
}

QJsonObject PackSync::buildSnapshotJson(const GameEntry &game,
                                        const ProfileEntry &profile,
                                        const QString &stateRoot) {
    const ProtonReport proton = ProtonBridge::inspect(game, profile, stateRoot);
    QJsonArray modsArr;
    for (const ModEntry &m : profile.mods) {
        QJsonObject obj = m.toJson();
        obj.remove("stagingPath"); // Machine-local path should not leak into shared bundles.
        modsArr.append(obj);
    }

    QJsonArray overridesArr;
    for (const QString &ov : proton.effectiveOverrides)
        overridesArr.append(ov);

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
        {"dllOverrides", overridesArr},
        {"mods", modsArr},
    };
}

bool PackSync::exportSnapshotJson(const GameEntry &game,
                                  const ProfileEntry &profile,
                                  const QString &stateRoot,
                                  const QString &destPath,
                                  QString *error) {
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QSaveFile out(destPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("Cannot open snapshot output: ") + out.errorString();
        return false;
    }
    const QJsonObject snap = buildSnapshotJson(game, profile, stateRoot);
    out.write(QJsonDocument(snap).toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Cannot commit snapshot: ") + out.errorString();
        return false;
    }
    return true;
}

bool PackSync::exportUniversalBundleZip(const GameEntry &game,
                                        const ProfileEntry &profile,
                                        const Deployer &deployer,
                                        const QString &destZipPath,
                                        QString *error) {
    QTemporaryDir temp;
    if (!temp.isValid()) {
        if (error)
            *error = QStringLiteral("Failed to create temporary build directory for bundle.");
        return false;
    }

    if (!exportSnapshotJson(game, profile, deployer.dataRoot(), temp.filePath("modbox-pack.json"), error))
        return false;

    // Bundle staged files for every local/recomp/custom mod so friends get an exact 1:1 pack
    // even for mods that are not on Thunderstore or Nexus.
    for (const ModEntry &m : profile.mods) {
        if (m.stagingPath.isEmpty() || !QDir(m.stagingPath).exists())
            continue;
        copyFilesToDir(m.stagingPath, temp.filePath("staged/" + m.id));
    }

    // Bundle modified config files, preserving their relative path inside the game folder.
    const QStringList configs = ConfigEditor::discoverConfigFiles(game, profile);
    const QDir gameDir(game.installPath);
    for (const QString &cfg : configs) {
        QString rel = QDir::cleanPath(gameDir.relativeFilePath(cfg));
        if (rel.isEmpty() || rel.startsWith("..") || QDir::isAbsolutePath(rel))
            rel = QStringLiteral("BepInEx/config/") + QFileInfo(cfg).fileName();
        const QString dst = temp.filePath("configs/" + rel);
        QDir().mkpath(QFileInfo(dst).absolutePath());
        QFile::copy(cfg, dst);
    }

    return createZipFromDir(temp.path(), destZipPath, error);
}

bool PackSync::importUniversalBundle(const GameEntry &game,
                                     const QString &targetProfileName,
                                     const QString &bundlePath,
                                     const Deployer &deployer,
                                     QString *summaryOut,
                                     QString *error) {
    QFileInfo fi(bundlePath);
    if (!fi.exists()) {
        if (error)
            *error = QStringLiteral("Bundle does not exist: ") + bundlePath;
        return false;
    }

    QString profileName = targetProfileName.trimmed();
    QJsonObject manifest;
    QTemporaryDir temp;
    bool isZip = !bundlePath.endsWith(".json", Qt::CaseInsensitive);

    if (isZip) {
        if (!temp.isValid()) {
            if (error)
                *error = QStringLiteral("Cannot create temporary extraction directory.");
            return false;
        }
        if (!Deployer::extractArchive(bundlePath, temp.path(), error))
            return false;
        QFile mf(temp.filePath("modbox-pack.json"));
        if (!mf.open(QIODevice::ReadOnly)) {
            // Check if this is an r2modman .r2z archive instead!
            QFile r2x(temp.filePath("export.r2x"));
            if (r2x.open(QIODevice::ReadOnly)) {
                R2ProfileImport r2;
                parseExportR2xYaml(QString::fromUtf8(r2x.readAll()), &r2);
                if (profileName.isEmpty())
                    profileName = r2.profileName.isEmpty() ? QStringLiteral("Imported") : r2.profileName;
                deployer.createProfile(game.id, profileName);
                if (summaryOut)
                    *summaryOut = QStringLiteral("Imported r2modman profile '%1' (%2 Thunderstore mods listed).")
                                      .arg(profileName)
                                      .arg(r2.modStrings.size());
                return true;
            }
            if (error)
                *error = QStringLiteral("Archive is missing modbox-pack.json.");
            return false;
        }
        manifest = QJsonDocument::fromJson(mf.readAll()).object();
    } else {
        QFile mf(bundlePath);
        if (!mf.open(QIODevice::ReadOnly)) {
            if (error)
                *error = QStringLiteral("Cannot read snapshot JSON: ") + bundlePath;
            return false;
        }
        manifest = QJsonDocument::fromJson(mf.readAll()).object();
    }

    if (profileName.isEmpty())
        profileName = manifest.value("profile").toString("Imported");
    if (profileName.compare("Vanilla", Qt::CaseInsensitive) == 0)
        profileName = QStringLiteral("Imported");

    GameModState state = deployer.loadState(game.id);
    if (!state.findProfile(profileName))
        deployer.createProfile(game.id, profileName);

    int stagedRestored = 0;
    int remoteListed = 0;
    const QJsonArray modsArr = manifest.value("mods").toArray();
    for (const QJsonValue &v : modsArr) {
        ModEntry mod = ModEntry::fromJson(v.toObject());
        // The id names a folder inside the pack; one like "../../.ssh" would pull in the user's own files.
        if (mod.id != Deployer::sanitizeModId(mod.id))
            continue;
        if (isZip && QDir(temp.filePath("staged/" + mod.id)).exists()) {
            QString installErr;
            if (deployer.installFromPath(game, profileName, temp.filePath("staged/" + mod.id), mod, nullptr, &installErr)) {
                deployer.setModEnabled(game.id, profileName, mod.id, mod.enabled);
                ++stagedRestored;
            }
        } else {
            ++remoteListed;
        }
    }

    int configsRestored = 0;
    if (isZip && QDir(temp.filePath("configs")).exists())
        configsRestored = restoreConfigsFromDir(temp.filePath("configs"), game.installPath);

    // Apply DLL overrides from snapshot onto the profile.
    state = deployer.loadState(game.id);
    if (ProfileEntry *p = state.findProfile(profileName)) {
        for (const QJsonValue &ov : manifest.value("dllOverrides").toArray()) {
            const QString s = ov.toString();
            if (!s.isEmpty() && !p->dllOverrides.contains(s))
                p->dllOverrides << s;
        }
        state.activeProfile = profileName;
        deployer.saveState(state);
    }

    if (summaryOut) {
        QStringList extras;
        if (configsRestored > 0)
            extras << QStringLiteral("%1 config(s) restored").arg(configsRestored);
        if (remoteListed > 0)
            extras << QStringLiteral("%1 remote references").arg(remoteListed);
        *summaryOut = QStringLiteral("Imported profile '%1': %2 mods restored directly%3.")
                          .arg(profileName)
                          .arg(stagedRestored)
                          .arg(extras.isEmpty() ? QString() : QStringLiteral(", ") + extras.join(", "));
    }
    return true;
}

int PackSync::restoreConfigsFromDir(const QString &configsRoot,
                                    const QString &gameInstallPath,
                                    const QString &baseSubdir) {
    if (configsRoot.isEmpty() || gameInstallPath.isEmpty() || !QDir(configsRoot).exists() || !QDir(gameInstallPath).exists())
        return 0;

    const QString canonicalRoot = QFileInfo(gameInstallPath).canonicalFilePath();
    if (canonicalRoot.isEmpty())
        return 0;

    int restored = 0;
    QDir srcRoot(configsRoot);
    QDirIterator it(configsRoot, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString srcPath = it.next();
        QString rel = srcRoot.relativeFilePath(srcPath);
        rel.replace('\\', '/');
        if (rel.isEmpty() || rel.startsWith('/') || rel.contains(".."))
            continue;
        const QStringList parts = rel.split('/', Qt::SkipEmptyParts);
        if (parts.isEmpty() || parts.contains(".") || parts.contains(".."))
            continue;

        // Flat configs (older bundles) or explicit baseSubdir (r2modman config/) belong under BepInEx/config/.
        QString targetRel;
        if (!baseSubdir.isEmpty())
            targetRel = baseSubdir + "/" + rel;
        else
            targetRel = parts.size() == 1 ? (QStringLiteral("BepInEx/config/") + rel) : rel;
        const QString targetPath = QDir::cleanPath(canonicalRoot + "/" + targetRel);
        if (!targetPath.startsWith(canonicalRoot + "/"))
            continue;

        const QFileInfo dstInfo(targetPath);
        if (dstInfo.isSymLink())
            continue;

        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly))
            continue;
        QDir().mkpath(dstInfo.absolutePath());
        QSaveFile out(targetPath);
        out.setDirectWriteFallback(false);
        if (!out.open(QIODevice::WriteOnly))
            continue;
        out.write(in.readAll());
        if (out.commit())
            ++restored;
    }
    return restored;
}

QByteArray PackSync::encodeR2ModmanPayload(const ProfileEntry &profile, QString *error) {
    QTemporaryDir temp;
    if (!temp.isValid()) {
        if (error)
            *error = QStringLiteral("Failed to create temp dir for r2modman export.");
        return {};
    }

    QString yaml;
    yaml += "profileName: " + profile.name + "\n";
    yaml += "mods:\n";
    for (const ModEntry &m : profile.mods) {
        const QStringList parts = m.version.split('.');
        const int major = parts.size() > 0 ? parts[0].toInt() : 1;
        const int minor = parts.size() > 1 ? parts[1].toInt() : 0;
        const int patch = parts.size() > 2 ? parts[2].toInt() : 0;
        const QString modKey = m.author.isEmpty() ? m.id : (m.author + "-" + m.name);
        yaml += "  - name: " + modKey + "\n";
        yaml += "    version:\n";
        yaml += "      major: " + QString::number(major) + "\n";
        yaml += "      minor: " + QString::number(minor) + "\n";
        yaml += "      patch: " + QString::number(patch) + "\n";
        yaml += QStringLiteral("    enabled: %1\n").arg(m.enabled ? "true" : "false");
    }

    QFile r2x(temp.filePath("export.r2x"));
    if (!r2x.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot write export.r2x.");
        return {};
    }
    r2x.write(yaml.toUtf8());
    r2x.close();

    const QString zipPath = temp.filePath("profile.r2z");
    if (!createZipFromDir(temp.path(), zipPath, error))
        return {};

    QFile zipFile(zipPath);
    if (!zipFile.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Cannot read generated .r2z zip.");
        return {};
    }
    return QByteArray("#r2modman\n") + zipFile.readAll().toBase64();
}

bool PackSync::parseExportR2xYaml(const QString &yamlText, R2ProfileImport *out) {
    if (!out)
        return false;
    const QStringList lines = yamlText.split('\n');
    QString currentName;
    int major = 1, minor = 0, patch = 0;
    bool enabled = true;

    auto flushMod = [&]() {
        if (currentName.isEmpty())
            return;
        const QString dep = QStringLiteral("%1-%2.%3.%4").arg(currentName).arg(major).arg(minor).arg(patch);
        out->modStrings << dep;
        out->enabledByMod.insert(currentName, enabled);
        currentName.clear();
        major = 1;
        minor = 0;
        patch = 0;
        enabled = true;
    };

    auto unquote = [](QString v) {
        v = v.trimmed();
        if (v.size() >= 2 && ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith('\'') && v.endsWith('\''))))
            return v.mid(1, v.size() - 2);
        return v;
    };

    for (const QString &raw : lines) {
        const QString trimmed = raw.trimmed();
        if (trimmed.startsWith("profileName:")) {
            out->profileName = unquote(trimmed.mid(QStringLiteral("profileName:").size()));
        } else if (trimmed.startsWith("- name:")) {
            flushMod();
            currentName = unquote(trimmed.mid(QStringLiteral("- name:").size()));
        } else if (trimmed.startsWith("major:")) {
            major = trimmed.mid(QStringLiteral("major:").size()).trimmed().toInt();
        } else if (trimmed.startsWith("minor:")) {
            minor = trimmed.mid(QStringLiteral("minor:").size()).trimmed().toInt();
        } else if (trimmed.startsWith("patch:")) {
            patch = trimmed.mid(QStringLiteral("patch:").size()).trimmed().toInt();
        } else if (trimmed.startsWith("enabled:")) {
            enabled = trimmed.mid(QStringLiteral("enabled:").size()).trimmed().compare("false", Qt::CaseInsensitive) != 0;
        }
    }
    flushMod();
    return !out->profileName.isEmpty() || !out->modStrings.isEmpty();
}

bool PackSync::decodeR2ModmanPayload(const QByteArray &rawPayload,
                                     const QString &extractDir,
                                     R2ProfileImport *out,
                                     QString *error) {
    QByteArray trimmed = rawPayload.trimmed();
    if (trimmed.startsWith("#r2modman")) {
        const int nl = trimmed.indexOf('\n');
        trimmed = nl >= 0 ? trimmed.mid(nl + 1).trimmed() : trimmed.mid(9).trimmed();
    }
    const QByteArray zipBytes = QByteArray::fromBase64(trimmed);
    if (zipBytes.isEmpty()) {
        if (error)
            *error = QStringLiteral("Invalid r2modman base64 payload.");
        return false;
    }

    QDir().mkpath(extractDir);
    const QString zipPath = extractDir + "/payload.r2z";
    QFile f(zipPath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("Cannot write temporary .r2z payload.");
        return false;
    }
    f.write(zipBytes);
    f.close();

    if (!Deployer::extractArchive(zipPath, extractDir, error))
        return false;
    QFile::remove(zipPath);

    QFile r2x(extractDir + "/export.r2x");
    if (!r2x.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Decoded r2modman archive does not contain export.r2x.");
        return false;
    }
    if (out) {
        out->extractedDir = extractDir;
        return parseExportR2xYaml(QString::fromUtf8(r2x.readAll()), out);
    }
    return true;
}

QString PackSync::detectLanIpAddress() {
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)
            || !(iface.flags() & QNetworkInterface::IsRunning)
            || (iface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() == QAbstractSocket::IPv4Protocol && !addr.isLoopback())
                return addr.toString();
        }
    }
    return QStringLiteral("127.0.0.1");
}

bool PackSync::startLanShare(const QString &filePath, QString *urlOut, QString *error) {
    stopLanShare();
    if (!QFileInfo::exists(filePath)) {
        if (error)
            *error = QStringLiteral("File to share does not exist: ") + filePath;
        return false;
    }
    if (!m_server.listen(QHostAddress::AnyIPv4, 0)) {
        if (error)
            *error = QStringLiteral("Cannot start LAN share server: ") + m_server.errorString();
        return false;
    }
    m_sharedFilePath = filePath;
    const QString ip = detectLanIpAddress();
    m_shareUrl = QStringLiteral("http://%1:%2/%3")
                     .arg(ip)
                     .arg(m_server.serverPort())
                     .arg(QFileInfo(filePath).fileName());
    if (urlOut)
        *urlOut = m_shareUrl;
    emit lanShareChanged();
    return true;
}

void PackSync::stopLanShare() {
    if (m_server.isListening())
        m_server.close();
    if (!m_shareUrl.isEmpty()) {
        m_shareUrl.clear();
        m_sharedFilePath.clear();
        emit lanShareChanged();
    }
}
