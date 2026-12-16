#include "deployer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <filesystem>

#include "gamediscovery.h"
#include "protonbridge.h"

namespace {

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

void removeEmptyParents(const QString &filePath, const QString &stopAtRoot) {
    const QString cleanRoot = QDir::cleanPath(stopAtRoot);
    QDir dir = QFileInfo(filePath).dir();
    while (QDir::cleanPath(dir.absolutePath()) != cleanRoot
           && QDir::cleanPath(dir.absolutePath()).startsWith(cleanRoot + "/")) {
        if (!dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty())
            break;
        const QString toRemove = dir.absolutePath();
        dir.cdUp();
        dir.rmdir(QFileInfo(toRemove).fileName());
    }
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
        {"deployedProfile", deployedProfile},
        {"deployedFingerprint", deployedFingerprint},
        {"setupCompleted", setupCompleted},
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
    s.deployedProfile = obj.value("deployedProfile").toString();
    s.deployedFingerprint = obj.value("deployedFingerprint").toString();
    s.setupCompleted = obj.value("setupCompleted").toBool(false);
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
            const QStringList entries = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
            for (const QString &entry : entries) {
                if (entry.compare(part, Qt::CaseInsensitive) == 0) {
                    matched = entry;
                    break;
                }
            }
        }
        resolved << matched;
        current += "/" + matched;
    }
    return resolved.join('/');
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
        if (!ok && !QStandardPaths::findExecutable("tar").isEmpty())
            ok = runTool("tar", {"-xf", archivePath, "-C", destDir}, &toolErr);
    } else {
        if (!QStandardPaths::findExecutable("bsdtar").isEmpty())
            ok = runTool("bsdtar", {"-xf", archivePath, "-C", destDir}, &toolErr);
        if (!ok && !QStandardPaths::findExecutable("tar").isEmpty())
            ok = runTool("tar", {"-xf", archivePath, "-C", destDir}, &toolErr);
        if (!ok && !QStandardPaths::findExecutable("unzip").isEmpty())
            ok = runTool("unzip", {"-o", "-q", archivePath, "-d", destDir}, &toolErr);
    }

    if (!ok) {
        if (error)
            *error = QStringLiteral("Failed to extract archive (%1): %2").arg(QFileInfo(archivePath).fileName(), toolErr);
        return false;
    }

    // Normalize Windows-style backslashes inside extracted filenames (common in Windows-created zips on Linux).
    QStringList backslashFiles;
    {
        QDir root(destDir);
        QDirIterator bsIt(destDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (bsIt.hasNext()) {
            const QString abs = bsIt.next();
            const QString rel = root.relativeFilePath(abs);
            if (rel.contains('\\'))
                backslashFiles << rel;
        }
    }
    for (const QString &badRel : backslashFiles) {
        QString fixedRel = badRel;
        fixedRel.replace('\\', '/');
        while (fixedRel.startsWith('/'))
            fixedRel.remove(0, 1);
        const QString srcAbs = destDir + "/" + badRel;
        if (!isSafeRelativePath(fixedRel)) {
            QFile::remove(srcAbs);
            continue;
        }
        const QString dstAbs = destDir + "/" + fixedRel;
        if (srcAbs == dstAbs)
            continue;
        QDir().mkpath(QFileInfo(dstAbs).absolutePath());
        QFile::remove(dstAbs);
        if (QFile::rename(srcAbs, dstAbs))
            removeEmptyParents(srcAbs, destDir);
    }

    // Security audit: remove any symlinks or escaping paths that might have arrived from untrusted archives.
    const QString canonDest = QFileInfo(destDir).canonicalFilePath();
    QDirIterator it(destDir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString entry = it.next();
        QFileInfo fi(entry);
        if (fi.isSymLink()) {
            const QString target = QFileInfo(fi.symLinkTarget()).canonicalFilePath();
            if (!target.startsWith(canonDest + "/"))
                QFile::remove(entry);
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

bool Deployer::createProfile(const QString &gameId, const QString &name, const QString &cloneFrom, QString *error) const {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            *error = QStringLiteral("Profile name cannot be empty.");
        return false;
    }
    GameModState state = loadState(gameId);
    if (state.findProfile(trimmed)) {
        if (error)
            *error = QStringLiteral("A profile named '%1' already exists.").arg(trimmed);
        return false;
    }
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

bool Deployer::deleteProfile(const QString &gameId, const QString &name, QString *error) const {
    GameModState state = loadState(gameId);
    if (name.compare("Vanilla", Qt::CaseInsensitive) == 0 || name.compare("Default", Qt::CaseInsensitive) == 0) {
        if (error)
            *error = QStringLiteral("Built-in profiles (Vanilla and Default) cannot be deleted.");
        return false;
    }
    for (int i = 0; i < state.profiles.size(); ++i) {
        if (state.profiles[i].name.compare(name, Qt::CaseInsensitive) == 0) {
            state.profiles.removeAt(i);
            if (state.activeProfile.compare(name, Qt::CaseInsensitive) == 0)
                state.activeProfile = QStringLiteral("Default");
            return saveState(state, error);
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

    // Smart wrapper unwrapping: many Nexus/GitHub zips wrap the real mod tree inside one top-level
    // folder (e.g. "CoolMod-123-1-0/BepInEx/plugins/Cool.dll" or "CET/bin/x64/...").
    QString wrapperPrefix;
    {
        QSet<QString> topDirs;
        bool hasTopPayloadFile = false;
        for (const QString &f : stagedFiles) {
            if (isMetadataBoilerplateFile(f))
                continue;
            const int slash = f.indexOf('/');
            if (slash < 0) {
                hasTopPayloadFile = true;
                break;
            }
            topDirs.insert(f.left(slash));
        }
        if (!hasTopPayloadFile && topDirs.size() == 1) {
            const QString onlyDir = *topDirs.cbegin();
            const QString lowerDir = onlyDir.toLower();
            static const QSet<QString> knownRoots = {
                "bepinex", "plugins", "patchers", "config", "monomod", "core",
                "mods", "dlc", "r6", "red4ext", "archive", "bin", "engine",
                "ue4ss", "mod", "pak", "cfg", "content", "data", "scripts",
            };
            const bool isWitcherFolder = game.loaderType == "REDengine"
                                         && QDir(game.installPath + "/content").exists()
                                         && (lowerDir.startsWith("mod") || lowerDir.startsWith("dlc"));
            const bool isBepInExPack = lowerDir.startsWith("bepinexpack");
            if (!knownRoots.contains(lowerDir) && !isWitcherFolder && !isBepInExPack) {
                const QString candidate = onlyDir + "/";
                bool looksLikeWrappedMod = false;
                for (const QString &f : stagedFiles) {
                    if (!f.startsWith(candidate))
                        continue;
                    const QString inner = f.mid(candidate.size()).toLower();
                    if (inner.startsWith("bepinex/") || inner.startsWith("plugins/") || inner.startsWith("patchers/")
                        || inner.startsWith("config/") || inner.startsWith("r6/") || inner.startsWith("red4ext/")
                        || inner.startsWith("archive/") || inner.startsWith("bin/") || inner.startsWith("mods/")
                        || inner.startsWith("ue4ss/") || inner.startsWith("mod/") || inner.startsWith("pak/")
                        || inner == "winhttp.dll" || inner == "dwmapi.dll" || inner == "doorstop_config.ini"
                        || inner.endsWith(".pak") || inner.endsWith(".asi")) {
                        looksLikeWrappedMod = true;
                        break;
                    }
                }
                if (looksLikeWrappedMod)
                    wrapperPrefix = candidate;
            }
        }
    }

    auto logicalPath = [&](const QString &stagedRel) {
        if (!wrapperPrefix.isEmpty() && stagedRel.startsWith(wrapperPrefix))
            return stagedRel.mid(wrapperPrefix.size());
        return stagedRel;
    };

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
    auto stagedHas = [&](const QString &path) {
        return std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [&](const QString &f) {
            return logicalPath(f).compare(path, Qt::CaseInsensitive) == 0;
        });
    };

    // BepInEx's own release zip: Windows uses winhttp.dll + doorstop_config.ini,
    // native Linux uses libdoorstop.so + run_bepinex.sh (plus dotnet/ for IL2CPP).
    const bool isWindowsBepInEx = stagedHas("winhttp.dll") && stagedHas("doorstop_config.ini");
    const bool isLinuxBepInEx = stagedHas("libdoorstop.so") && stagedHas("run_bepinex.sh");
    if (isWindowsBepInEx || isLinuxBepInEx) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bepinex");
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            if (!isMetadataBoilerplateFile(lp) && lp.compare("changelog.txt", Qt::CaseInsensitive) != 0)
                map.insert(f, lp);
        }
        return map;
    }

    // UE4SS itself: the proxy DLL goes next to the shipping exe, with ue4ss/ beside it.
    if (stagedHas("ue4ss/UE4SS.dll") && stagedHas("dwmapi.dll") && !unrealWin64.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            if (!isMetadataBoilerplateFile(lp))
                map.insert(f, unrealWin64 + "/" + lp);
        }
        return map;
    }

    // Thunderstore's Unreal layout: mod/ is a UE4SS mod, pak/ holds blueprint paks, cfg/ configs.
    const bool thunderstoreUnreal = std::any_of(stagedFiles.cbegin(), stagedFiles.cend(), [&](const QString &f) {
        const QString lp = logicalPath(f);
        return lp.startsWith("mod/", Qt::CaseInsensitive) || lp.startsWith("pak/", Qt::CaseInsensitive);
    });
    if (thunderstoreUnreal && !unrealWin64.isEmpty() && !unrealPaks.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        const QString project = unrealPaks.left(unrealPaks.size() - QStringLiteral("/Content/Paks").size());
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            const QString rest = lp.mid(4);
            if (lp.startsWith("mod/", Qt::CaseInsensitive))
                map.insert(f, unrealWin64 + "/ue4ss/Mods/" + modId + "/" + rest);
            else if (lp.startsWith("pak/", Qt::CaseInsensitive))
                map.insert(f, unrealPaks + "/LogicMods/" + modId + "/" + rest);
            else if (lp.startsWith("cfg/", Qt::CaseInsensitive))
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
        const QString lower = logicalPath(f).toLower();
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
            const QString lp = logicalPath(f);
            if (isMetadataBoilerplateFile(lp))
                continue;
            const QString lower = lp.toLower();
            if (lower.endsWith(".pak") || lower.endsWith(".utoc") || lower.endsWith(".ucas")) {
                const QString fileName = QFileInfo(lp).fileName();
                map.insert(f, unrealPaks + "/~mods/" + modId + "/" + fileName);
            }
        }
        return map;
    }

    if (hasUe4ssLua && !unrealWin64.isEmpty()) {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("ue4ss");
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            if (isMetadataBoilerplateFile(lp))
                continue;
            if (lp.startsWith("ue4ss/", Qt::CaseInsensitive))
                map.insert(f, unrealWin64 + "/" + lp);
            else
                map.insert(f, unrealWin64 + "/ue4ss/Mods/" + modId + "/" + lp);
        }
        return map;
    }

    if (hasBepInExStructure || game.loaderType == "BepInEx") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("bepinex");
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            if (isMetadataBoilerplateFile(lp))
                continue;
            const QString lower = lp.toLower();
            if (lower.startsWith("bepinex/")) {
                map.insert(f, lp);
            } else if (lower.startsWith("plugins/") || lower.startsWith("patchers/")
                       || lower.startsWith("config/") || lower.startsWith("monomod/")
                       || lower.startsWith("core/")) {
                map.insert(f, "BepInEx/" + lp);
            } else {
                map.insert(f, "BepInEx/plugins/" + modId + "/" + lp);
            }
        }
        return map;
    }

    if (hasAsi || game.loaderType == "ASI/DLL") {
        if (detectedKindOut)
            *detectedKindOut = QStringLiteral("asi_dll");
        for (const QString &f : stagedFiles) {
            const QString lp = logicalPath(f);
            if (isMetadataBoilerplateFile(lp))
                continue;
            map.insert(f, lp);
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
        const QString lp = logicalPath(f);
        if (isMetadataBoilerplateFile(lp))
            continue;
        map.insert(f, lp);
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

    GameModState state = loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile || profile->isVanilla) {
        if (error)
            *error = QStringLiteral("Cannot install mods into the Vanilla profile. Switch to Default or create a custom profile.");
        return false;
    }

    QString baseName = metadataHint.name.isEmpty() ? srcInfo.completeBaseName() : metadataHint.name;
    QString modId = metadataHint.id.isEmpty() ? sanitizeModId(baseName) : sanitizeModId(metadataHint.id);

    const QString stageDir = stagingRoot(game.id) + "/" + modId;
    QDir(stageDir).removeRecursively();
    QDir().mkpath(stageDir);

    QString hash;
    if (srcInfo.isDir()) {
        if (!copyDirRecursive(localPath, stageDir, error))
            return false;
    } else if (isArchivePath(localPath)) {
        hash = sha256File(localPath);
        if (!extractArchive(localPath, stageDir, error))
            return false;
    } else {
        hash = sha256File(localPath);
        const QString dst = stageDir + "/" + srcInfo.fileName();
        if (!QFile::copy(localPath, dst)) {
            if (error)
                *error = QStringLiteral("Failed to copy mod file into staging.");
            return false;
        }
    }

    // For native Linux BepInEx archives, auto-configure executable_name in run_bepinex.sh and mark executable.
    const QString runBep = stageDir + "/run_bepinex.sh";
    if (QFileInfo::exists(runBep)) {
        const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath);
        if (!unity.executableName.isEmpty()) {
            QFile scriptFile(runBep);
            if (scriptFile.open(QIODevice::ReadOnly)) {
                QByteArray scriptBytes = scriptFile.readAll();
                scriptFile.close();
                const QByteArray target = "executable_name=\"\"";
                const QByteArray replacement = "executable_name=\"" + unity.executableName.toUtf8() + "\"";
                if (scriptBytes.contains(target)) {
                    scriptBytes.replace(target, replacement);
                    QSaveFile out(runBep);
                    out.setDirectWriteFallback(false);
                    if (out.open(QIODevice::WriteOnly)) {
                        out.write(scriptBytes);
                        out.commit();
                    }
                }
            }
        }
        QFile::setPermissions(runBep,
                              QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                  | QFile::ReadGroup | QFile::ExeGroup
                                  | QFile::ReadOther | QFile::ExeOther);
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
    mod.stagingPath = stageDir;
    if (!hash.isEmpty())
        mod.sha256 = hash;

    QFile tsManifest(stageDir + "/manifest.json");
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

    if (existingIdx >= 0) {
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
    bool removed = false;
    for (int i = 0; i < p->mods.size(); ++i) {
        if (p->mods[i].id == modId) {
            p->mods.removeAt(i);
            removed = true;
            break;
        }
    }
    if (!removed)
        return false;

    // Only delete staging dir if no other profile references this modId.
    bool stillReferenced = false;
    for (const ProfileEntry &other : state.profiles) {
        for (const ModEntry &m : other.mods) {
            if (m.id == modId) {
                stillReferenced = true;
                break;
            }
        }
    }
    if (!stillReferenced)
        QDir(stagingRoot(gameId) + "/" + modId).removeRecursively();

    recomputeConflicts(p);
    return saveState(state, error);
}

void Deployer::recomputeConflicts(ProfileEntry *profile) {
    if (!profile)
        return;
    QHash<QString, QStringList> ownersByPath;
    for (ModEntry &m : profile->mods) {
        m.conflicts.clear();
        if (!m.enabled)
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

DeployResult Deployer::undeploy(const GameEntry &game, bool unpatchProton) const {
    DeployResult res;
    const QString recordPath = deploymentRecordPath(game.id);
    QFile recFile(recordPath);
    if (recFile.open(QIODevice::ReadOnly)) {
        const QJsonObject obj = QJsonDocument::fromJson(recFile.readAll()).object();
        recFile.close();

        // Remove all files/symlinks deployed by Modbox.
        const QJsonArray deployed = obj.value("deployed").toArray();
        for (const QJsonValue &v : deployed) {
            const QString rel = v.toString();
            if (!isSafeRelativePath(rel))
                continue;
            const QString fullPath = game.installPath + "/" + rel;
            QFileInfo fi(fullPath);
#ifdef Q_OS_WIN
            const bool ownedByModbox = fi.isFile() || fi.isSymLink();
#else
            const bool ownedByModbox = fi.isSymLink();
#endif
            if (ownedByModbox) {
                QFile::remove(fullPath);
                removeEmptyParents(fullPath, game.installPath);
            }
        }

        // Restore any backed-up vanilla originals.
        const QJsonArray backups = obj.value("backups").toArray();
        for (const QJsonValue &v : backups) {
            const QString rel = v.toString();
            if (!isSafeRelativePath(rel))
                continue;
            const QString bakPath = backupRoot(game.id) + "/" + rel;
            const QString origPath = game.installPath + "/" + rel;
            if (QFileInfo::exists(bakPath)) {
                QDir().mkpath(QFileInfo(origPath).absolutePath());
                QFile::remove(origPath);
                QFile::rename(bakPath, origPath);
                removeEmptyParents(bakPath, backupRoot(game.id));
            }
        }
        QFile::remove(recordPath);
    }

    if (unpatchProton && !game.protonPrefix.isEmpty())
        ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg");

    GameModState state = loadState(game.id);
    state.deployedProfile.clear();
    state.deployedFingerprint.clear();
    saveState(state);

    res.ok = true;
    res.message = QStringLiteral("Restored clean vanilla game directory.");
    return res;
}

DeployResult Deployer::deployProfile(const GameEntry &game, const QString &profileName, bool autoPatchProton) const {
    DeployResult res;
    if (!QDir(game.installPath).exists()) {
        res.ok = false;
        res.message = QStringLiteral("Game directory does not exist: ") + game.installPath;
        return res;
    }

    // Always start from a clean slate so removed/disabled mods leave zero stale symlinks.
    undeploy(game, false);

    GameModState state = loadState(game.id);
    ProfileEntry *profile = state.findProfile(profileName);
    if (!profile) {
        res.ok = false;
        res.message = QStringLiteral("Profile not found: ") + profileName;
        return res;
    }

    state.activeProfile = profile->name;

    if (profile->isVanilla) {
        if (autoPatchProton && !game.protonPrefix.isEmpty())
            ProtonBridge::unpatchUserReg(game.protonPrefix + "/user.reg");
        state.deployedProfile = profile->name;
        state.deployedFingerprint = GameModState::profileFingerprint(*profile);
        saveState(state);
        res.ok = true;
        res.message = QStringLiteral("Switched to clean Vanilla profile.");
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

    QSet<QString> deployedSet;
    QSet<QString> backupSet;
    int conflictsResolved = 0;

    for (const ModEntry &mod : enabledMods) {
        if (!QDir(mod.stagingPath).exists())
            continue;
        QString detectedKind;
        const QHash<QString, QString> mapping = computeFileMapping(game, mod.id, mod.stagingPath, &detectedKind);
        for (auto it = mapping.begin(); it != mapping.end(); ++it) {
            const QString stagedAbs = mod.stagingPath + "/" + it.key();
            const QString resolvedRel = resolveCaseInsensitivePath(game.installPath, it.value());
            if (!isSafeRelativePath(resolvedRel))
                continue;
            const QString targetAbs = game.installPath + "/" + resolvedRel;
            QDir().mkpath(QFileInfo(targetAbs).absolutePath());

            QFileInfo targetInfo(targetAbs);
            if (deployedSet.contains(resolvedRel)) {
                ++conflictsResolved;
                QFile::remove(targetAbs);
            } else if (targetInfo.exists() || targetInfo.isSymLink()) {
                if (!targetInfo.isSymLink()) {
                    // Back up real vanilla file before placing symlink!
                    const QString bakAbs = backupRoot(game.id) + "/" + resolvedRel;
                    QDir().mkpath(QFileInfo(bakAbs).absolutePath());
                    QFile::remove(bakAbs);
                    if (QFile::rename(targetAbs, bakAbs)) {
                        backupSet.insert(resolvedRel);
                        ++res.backupsCreated;
                    } else {
                        res.ok = false;
                        res.message = QStringLiteral("Failed to back up vanilla file: ") + resolvedRel;
                        return res;
                    }
                } else {
                    QFile::remove(targetAbs);
                }
            }

#ifdef Q_OS_WIN
            std::error_code linkEc;
            std::filesystem::create_hard_link(
                std::filesystem::path(stagedAbs.toStdWString()),
                std::filesystem::path(targetAbs.toStdWString()),
                linkEc);
            if (linkEc && !QFile::copy(stagedAbs, targetAbs)) {
                res.ok = false;
                res.message = QStringLiteral("Failed to deploy mod file: ") + resolvedRel;
                return res;
            }
#else
            if (!QFile::link(stagedAbs, targetAbs)) {
                res.ok = false;
                res.message = QStringLiteral("Failed to symlink mod file: ") + resolvedRel;
                return res;
            }
#endif
            deployedSet.insert(resolvedRel);
        }
    }

    // Write atomic deployment manifest.
    QJsonArray deployedArr, backupArr;
    QStringList deployedList = deployedSet.values();
    deployedList.sort();
    for (const QString &d : deployedList)
        deployedArr.append(d);
    QStringList backupList = backupSet.values();
    backupList.sort();
    for (const QString &b : backupList)
        backupArr.append(b);

    const QString recPath = deploymentRecordPath(game.id);
    QDir().mkpath(QFileInfo(recPath).absolutePath());
    QSaveFile recOut(recPath);
    recOut.setDirectWriteFallback(false);
    if (recOut.open(QIODevice::WriteOnly)) {
        const QJsonObject recObj = {
            {"gameId", game.id},
            {"profile", profile->name},
            {"deployed", deployedArr},
            {"backups", backupArr},
        };
        recOut.write(QJsonDocument(recObj).toJson(QJsonDocument::Indented));
        recOut.commit();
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
    if (autoPatchProton && proton.prefixExists) {
        if (!proton.effectiveOverrides.isEmpty())
            ProtonBridge::patchUserReg(proton.userRegPath, proton.effectiveOverrides);
        else
            ProtonBridge::unpatchUserReg(proton.userRegPath);
    }

    state.deployedProfile = profile->name;
    state.deployedFingerprint = GameModState::profileFingerprint(*profile);
    saveState(state);

    res.ok = true;
    res.filesDeployed = deployedList.size();
    res.conflictsResolved = conflictsResolved;
    res.message = QStringLiteral("Deployed %1 files for profile '%2'.").arg(res.filesDeployed).arg(profile->name);
    return res;
}
