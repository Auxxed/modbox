#include "protonbridge.h"

#include "pathsafety.h"

#include "gamediscovery.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include "filelock.h"

namespace {

const QHash<QString, QString> &knownInjectorDlls() {
    static const QHash<QString, QString> map = {
        {"winhttp.dll", "winhttp=n,b"},
        {"version.dll", "version=n,b"},
        {"dinput8.dll", "dinput8=n,b"},
        {"dsound.dll", "dsound=n,b"},
        {"dwmapi.dll", "dwmapi=n,b"},
        {"xinput1_3.dll", "xinput1_3=n,b"},
        {"xinput1_4.dll", "xinput1_4=n,b"},
        {"bink2w64.dll", "bink2w64=n,b"},
        {"dxgi.dll", "dxgi=n,b"},
        {"d3d11.dll", "d3d11=n,b"},
        {"d3d9.dll", "d3d9=n,b"},
        {"opengl32.dll", "opengl32=n,b"},
        {"winmm.dll", "winmm=n,b"},
        {"dwrite.dll", "dwrite=n,b"},
    };
    return map;
}

QString regModeForShort(const QString &shortMode) {
    static const QHash<QString, QString> modes = {
        {"n,b", "native,builtin"}, {"b,n", "builtin,native"}, {"n", "native"}, {"b", "builtin"},
    };
    return modes.value(shortMode);
}

// Earlier versions marked their lines with comments; still stripped when found.
const QString kMarkerBegin = QStringLiteral("; --- modbox-dll-overrides-begin ---");
const QString kMarkerEnd = QStringLiteral("; --- modbox-dll-overrides-end ---");

QString overrideRecordPath(const QString &userRegPath) {
    return QFileInfo(userRegPath).absolutePath() + "/modbox-overrides.json";
}

bool writeAtomically(const QString &path, const QByteArray &contents, QString *error) {
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    if (out.open(QIODevice::WriteOnly) && out.write(contents) == contents.size() && out.commit())
        return true;
    if (error)
        *error = ProtonBridge::tr("Couldn't save %1: %2").arg(QFileInfo(path).fileName(), out.errorString());
    return false;
}

// user.reg as lines (read as Latin-1, so every byte survives the round trip), with the range of the DllOverrides section's values.
struct OverrideSection {
    QStringList lines;
    int begin = -1;
    int end = -1;

    explicit OverrideSection(const QString &text) : lines(text.split('\n')) {
        for (int i = 0; i < lines.size(); ++i) {
            if (begin < 0) {
                if (lines[i].startsWith(QStringLiteral("[Software\\\\Wine\\\\DllOverrides]"), Qt::CaseInsensitive))
                    begin = end = i + 1;
            } else if (lines[i].startsWith('[')) {
                break;
            } else if (!lines[i].trimmed().isEmpty()) {
                end = i + 1;
            }
        }
    }

    int find(const QString &dll) const {
        const QString key = QStringLiteral("\"%1\"=").arg(dll);
        for (int i = begin; begin >= 0 && i < end; ++i) {
            if (lines[i].startsWith(key, Qt::CaseInsensitive))
                return i;
        }
        return -1;
    }

    QString value(const QString &dll) const {
        const int i = find(dll);
        return i < 0 ? QString() : lines[i].mid(dll.size() + 3).trimmed();
    }

    void set(const QString &dll, const QString &quotedValue) {
        const QString line = QStringLiteral("\"%1\"=%2").arg(dll, quotedValue);
        const int i = find(dll);
        if (i >= 0) {
            lines[i] = line;
            return;
        }
        if (begin < 0) {
            while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
                lines.removeLast();
            lines << QString() << QStringLiteral("[Software\\\\Wine\\\\DllOverrides] 1700000000") << QString();
            begin = end = lines.size() - 1;
        }
        lines.insert(end++, line);
    }

    void remove(const QString &dll) {
        const int i = find(dll);
        if (i >= 0) {
            lines.removeAt(i);
            --end;
        }
    }
};

// What Modbox changed in one prefix. Games can share a prefix (Lutris runs every game without one
// of its own in umu-default), so it lists the overrides each game asked for and wires them all.
struct OverrideRecord {
    QJsonObject games; // game id -> ["winhttp=n,b", ...]
    QJsonObject dlls;  // dll -> {"set", "previous"}

    static OverrideRecord read(const QString &userRegPath) {
        QFile f(overrideRecordPath(userRegPath));
        if (!f.open(QIODevice::ReadOnly))
            return {};
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        if (obj.value("games").isObject())
            return {obj.value("games").toObject(), obj.value("dlls").toObject()};
        // Modbox 7c48463 wrote the dlls at the top level and knew no games. They stay wired under no
        // game's name until the one that needs them turns up.
        QJsonArray unowned;
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            const QString norm = ProtonBridge::normalizeOverride(it.key() + "=" + it.value().toObject().value("set").toString().remove('"'));
            if (!norm.isEmpty())
                unowned.append(norm);
        }
        return {unowned.isEmpty() ? QJsonObject() : QJsonObject{{QString(), unowned}}, obj};
    }

    bool write(const QString &userRegPath, QString *error) const;
};

// Puts back what patchUserReg replaced. Keys changed since then belong to the user and stay.
QString revertedText(QString text, const QJsonObject &record) {
    const int beginIdx = text.indexOf(kMarkerBegin);
    const int endIdx = beginIdx < 0 ? -1 : text.indexOf(kMarkerEnd, beginIdx);
    if (endIdx >= 0) {
        int afterEnd = endIdx + kMarkerEnd.size();
        if (afterEnd < text.size() && text[afterEnd] == '\n')
            ++afterEnd;
        text.remove(beginIdx, afterEnd - beginIdx);
    }
    OverrideSection section(text);
    for (auto it = record.begin(); it != record.end(); ++it) {
        const QJsonObject entry = it.value().toObject();
        if (section.value(it.key()) != entry.value("set").toString())
            continue;
        const QString previous = entry.value("previous").toString();
        if (previous.isEmpty())
            section.remove(it.key());
        else
            section.set(it.key(), previous);
    }
    return section.lines.join('\n');
}

bool OverrideRecord::write(const QString &userRegPath, QString *error) const {
    const QString path = overrideRecordPath(userRegPath);
    if (games.isEmpty() && dlls.isEmpty())
        return !QFileInfo::exists(path) || QFile::remove(path);
    return writeAtomically(path, QJsonDocument(QJsonObject{{"games", games}, {"dlls", dlls}}).toJson(), error);
}

// Makes the registry match what one game now asks for (nothing, to revert it), next to what the
// other games in the same prefix still need. `formerly` is what the game had wired until now.
bool wire(const QString &userRegPath, const QString &gameId, const QStringList &overrides, const QStringList &formerly, QString *error) {
    // Two games can share a prefix, so their own locks don't keep them apart here.
    const FileLock lock(QFileInfo(userRegPath).absolutePath(), O_RDONLY | O_DIRECTORY, 5000);
    if (!lock.held()) {
        if (error)
            *error = ProtonBridge::tr("Proton is being set up for another game. Try again in a moment.");
        return false;
    }
    QFile file(userRegPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = ProtonBridge::tr("Couldn't open %1. Start the game once so Proton can set it up.").arg(userRegPath);
        return false;
    }
    const QString original = QString::fromLatin1(file.readAll());
    file.close();

    const OverrideRecord before = OverrideRecord::read(userRegPath);
    OverrideRecord after;
    after.games = before.games;
    after.games.remove(gameId);

    // Overrides no game is named for go to this one when it needs them or had them, or when the
    // prefix is its own.
    if (const QJsonArray unowned = after.games.take(QString()).toArray(); !unowned.isEmpty()
        && !userRegPath.contains("/compatdata/" + gameId.section('-', -1) + "/")) {
        QSet<QString> claimed;
        for (const QString &ov : overrides + formerly)
            claimed.insert(ProtonBridge::normalizeOverride(ov).section('=', 0, 0));
        QJsonArray left;
        for (const QJsonValue &ov : unowned) {
            if (!claimed.contains(ov.toString().section('=', 0, 0)))
                left.append(ov);
        }
        if (!left.isEmpty())
            after.games.insert(QString(), left);
    }

    // This game's own entries go last, so they win over another game's different mode.
    QStringList all;
    for (const QJsonValue &list : std::as_const(after.games)) {
        for (const QJsonValue &ov : list.toArray())
            all << ProtonBridge::normalizeOverride(ov.toString());
    }
    QJsonArray own;
    for (const QString &ov : overrides) {
        const QString norm = ProtonBridge::normalizeOverride(ov);
        if (norm.isEmpty())
            continue;
        own.append(norm);
        all << norm;
    }
    if (!own.isEmpty())
        after.games.insert(gameId, own);

    // Start from the user's own keys, so an override that is no longer needed goes away.
    const QString reverted = revertedText(original, before.dlls);
    const OverrideSection users(reverted);
    OverrideSection section(reverted);
    for (const QString &norm : std::as_const(all)) {
        const int eq = norm.indexOf('=');
        if (eq <= 0)
            continue;
        const QString dll = norm.left(eq);
        const QString wanted = QStringLiteral("\"%1\"").arg(regModeForShort(norm.mid(eq + 1)));
        const QString previous = users.value(dll);
        section.set(dll, wanted);
        if (previous == wanted)
            after.dlls.remove(dll);
        else
            after.dlls.insert(dll, QJsonObject{{"set", wanted}, {"previous", previous}});
    }

    // The record covers both the old and the new keys while the registry changes hands: a crash in
    // between must not lose the user's own values or forget a key Modbox set.
    OverrideRecord during = after;
    for (auto it = before.dlls.begin(); it != before.dlls.end(); ++it) {
        if (!during.dlls.contains(it.key()))
            during.dlls.insert(it.key(), it.value());
    }
    const QString patched = section.lines.join('\n');
    if (patched != original) {
        if (!during.write(userRegPath, error) || !writeAtomically(userRegPath, patched.toLatin1(), error))
            return false;
    }
    return after.write(userRegPath, error);
}

} // namespace

QString ProtonBridge::normalizeOverride(const QString &raw) {
    static const QRegularExpression dllRe(QStringLiteral("\\A\\*?[a-z0-9_][a-z0-9_.+-]{0,63}\\z"));
    const QString text = raw.trimmed().toLower();
    const int eq = text.indexOf('=');
    QString dll = (eq < 0 ? text : text.left(eq)).trimmed();
    if (dll.endsWith(".dll"))
        dll.chop(4);
    QString mode = eq < 0 ? QStringLiteral("n,b") : text.mid(eq + 1);
    mode.remove(' ').replace("native", "n").replace("builtin", "b");
    if (!dllRe.match(dll).hasMatch() || regModeForShort(mode).isEmpty())
        return {};
    return dll + "=" + mode;
}

QStringList ProtonBridge::detectDllOverridesFromFiles(const QStringList &relativeFiles, const QString &loaderType) {
    QSet<QString> found;
    const auto &known = knownInjectorDlls();

    for (const QString &rel : relativeFiles) {
        const QString base = QFileInfo(rel).fileName().toLower();
        if (known.contains(base))
            found.insert(known.value(base));
        if (rel.contains("BepInEx/", Qt::CaseInsensitive) || base == "doorstop_config.ini")
            found.insert(QStringLiteral("winhttp=n,b"));
        if (rel.contains("GDWeave/", Qt::CaseInsensitive))
            found.insert(QStringLiteral("winmm=n,b"));
        if (rel.contains("ue4ss", Qt::CaseInsensitive) || base == "ue4ss-settings.ini")
            found.insert(QStringLiteral("dwmapi=n,b"));
        if (rel.startsWith("red4ext/", Qt::CaseInsensitive) || rel.contains("cyber_engine_tweaks", Qt::CaseInsensitive)) {
            found.insert(QStringLiteral("winmm=n,b"));
            found.insert(QStringLiteral("version=n,b"));
        }
    }

    if (found.isEmpty()) {
        if (loaderType == "BepInEx")
            found.insert(QStringLiteral("winhttp=n,b"));
        else if (loaderType == "MelonLoader") {
            found.insert(QStringLiteral("version=n,b"));
            found.insert(QStringLiteral("winhttp=n,b"));
        }
        else if (loaderType == "GDWeave")
            found.insert(QStringLiteral("winmm=n,b"));
        else if (loaderType == "UE4SS")
            found.insert(QStringLiteral("dwmapi=n,b"));
        else if (loaderType == "Lovely") {
            found.insert(QStringLiteral("version=n,b"));
            found.insert(QStringLiteral("winmm=n,b"));
        }
    }

    QStringList sorted = found.values();
    sorted.sort();
    return sorted;
}

QString ProtonBridge::formatWineDllOverrides(const QStringList &overrides) {
    QStringList cleaned;
    for (const QString &ov : overrides) {
        const QString n = normalizeOverride(ov);
        if (!n.isEmpty() && !cleaned.contains(n))
            cleaned << n;
    }
    return cleaned.join(';');
}

bool ProtonBridge::patchUserReg(const QString &userRegPath, const QString &gameId, const QStringList &overrides, QString *error, const QStringList &formerly) {
    return wire(userRegPath, gameId, overrides, formerly, error);
}

bool ProtonBridge::unpatchUserReg(const QString &userRegPath, const QString &gameId, QString *error, const QStringList &formerly) {
    return !QFileInfo::exists(userRegPath) || wire(userRegPath, gameId, {}, formerly, error);
}

bool ProtonBridge::isUserRegPatched(const QString &userRegPath, const QStringList &expectedOverrides) {
    QFile file(userRegPath);
    if (expectedOverrides.isEmpty() || !file.open(QIODevice::ReadOnly))
        return false;
    const OverrideSection section(QString::fromLatin1(file.readAll()));
    for (const QString &ov : expectedOverrides) {
        const QString norm = normalizeOverride(ov);
        const int eq = norm.indexOf('=');
        if (eq > 0 && section.value(norm.left(eq)) != QStringLiteral("\"%1\"").arg(regModeForShort(norm.mid(eq + 1))))
            return false;
    }
    return true;
}

bool ProtonBridge::writeLaunchWrapper(const QString &wrapperPath,
                                      const GameEntry &game,
                                      const QStringList &overrides,
                                      QString *error) {
    if (wrapperPath.isEmpty()) {
        if (error)
            *error = tr("Couldn't save %1: %2").arg(QStringLiteral("launch.sh"), QStringLiteral("invalid path"));
        return false;
    }
    QDir().mkpath(QFileInfo(wrapperPath).absolutePath());
    const QString ovString = formatWineDllOverrides(overrides);

    QString script;
    script += "#!/usr/bin/env bash\n";
    // A line break in the title would turn the rest of it into commands.
    QString title = game.title.simplified();
    title.removeIf([](QChar c) { return !c.isPrint(); });
    script += "# Generated by Modbox for " + title + "\n";
    script += "set -euo pipefail\n";
    if (!ovString.isEmpty()) {
        script += "if [ -n \"${WINEDLLOVERRIDES:-}\" ]; then\n";
        script += "  export WINEDLLOVERRIDES=\"" + ovString + ";${WINEDLLOVERRIDES}\"\n";
        script += "else\n";
        script += "  export WINEDLLOVERRIDES=\"" + ovString + "\"\n";
        script += "fi\n";
    }
    script += "exec \"$@\"\n";

    QSaveFile out(wrapperPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = tr("Couldn't save %1: %2").arg(QFileInfo(wrapperPath).fileName(), out.errorString());
        return false;
    }
    out.write(script.toUtf8());
    if (!out.commit()) {
        if (error)
            *error = tr("Couldn't save %1: %2").arg(QFileInfo(wrapperPath).fileName(), out.errorString());
        return false;
    }
    QFile::setPermissions(wrapperPath,
                          QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                              | QFile::ReadGroup | QFile::ExeGroup
                              | QFile::ReadOther | QFile::ExeOther);
    return true;
}

QString ProtonBridge::readSteamLaunchOptions(const QString &steamUserDataRoot, const QString &appId) {
    if (steamUserDataRoot.isEmpty() || appId.isEmpty())
        return {};
    QDir root(steamUserDataRoot);
    if (!root.exists())
        return {};

    const QRegularExpression appBlockRe(
        QStringLiteral("\"%1\"\\s*\\{[^\\{\\}]*?\"LaunchOptions\"\\s+\"([^\"]*)\"")
            .arg(QRegularExpression::escape(appId)),
        QRegularExpression::DotMatchesEverythingOption);

    for (const QString &userId : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile file(root.filePath(userId + "/config/localconfig.vdf"));
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        const QString text = QString::fromUtf8(file.readAll());
        const QRegularExpressionMatch m = appBlockRe.match(text);
        if (m.hasMatch())
            return m.captured(1);
    }
    return {};
}

ProtonReport ProtonBridge::inspect(const GameEntry &game,
                                   const ProfileEntry &profile,
                                   const QString &stateRoot,
                                   const QString &steamUserDataRoot) {
    ProtonReport r;
    r.isProton = game.isProton || !game.protonPrefix.isEmpty();
    r.prefixPath = game.protonPrefix;
    r.userRegPath = game.protonPrefix.isEmpty() ? QString() : game.protonPrefix + "/user.reg";
    r.prefixExists = !r.userRegPath.isEmpty() && QFileInfo::exists(r.userRegPath);
    r.wrapperScriptPath = childFile(stateRoot + "/launchers", game.id + "-launch.sh");

    QStringList deployedFiles;
    if (!profile.isVanilla) {
        for (const ModEntry &m : profile.mods) {
            if (m.enabled)
                deployedFiles.append(m.files);
        }
    }

    // A loader the user put in by hand. One that Modbox linked there itself goes away with its mod.
    const QString staged = childFile(QStringLiteral("/staging"), game.id);
    const auto ownLoader = [&](const QString &relative) {
        const QFileInfo file(game.installPath + "/" + relative);
        return file.exists() && !(file.isSymLink() && !staged.isEmpty() && QDir::cleanPath(file.symLinkTarget()).contains(staged + "/"));
    };
    bool hasOnDiskLoader = false;
    if (!profile.isVanilla && deployedFiles.isEmpty() && !game.installPath.isEmpty()) {
        if (game.loaderType == "BepInEx") {
            hasOnDiskLoader = ownLoader("winhttp.dll");
        } else if (game.loaderType == "Lovely") {
            hasOnDiskLoader = ownLoader("winmm.dll") || ownLoader("version.dll");
        } else if (game.loaderType == "MelonLoader") {
            hasOnDiskLoader = (ownLoader("version.dll") || (ownLoader("winhttp.dll") && !ownLoader("doorstop_config.ini")))
                              && QFileInfo(game.installPath + "/MelonLoader").isDir();
        } else if (game.loaderType == "GDWeave") {
            hasOnDiskLoader = ownLoader("winmm.dll") && QFileInfo(game.installPath + "/GDWeave").isDir();
        } else if (game.loaderType == "UE4SS") {
            hasOnDiskLoader = ownLoader("dwmapi.dll");
            const QStringList folders = QDir(game.installPath).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (auto it = folders.begin(); !hasOnDiskLoader && it != folders.end(); ++it)
                hasOnDiskLoader = ownLoader(*it + "/Binaries/Win64/dwmapi.dll");
        }
    }

    // BepInEx in a Linux game starts through its own script and has nothing to do with Wine.
    const bool nativeLoader = !profile.isVanilla && deployedFiles.contains("run_bepinex.sh") && GameDiscovery::inspectUnity(game.installPath).nativeLinux;

    r.detectedDlls = (profile.isVanilla || nativeLoader || (deployedFiles.isEmpty() && !hasOnDiskLoader))
                         ? QStringList()
                         : detectDllOverridesFromFiles(deployedFiles, game.loaderType);

    QStringList combined = r.detectedDlls;
    if (!profile.isVanilla) {
        for (const QString &extra : profile.dllOverrides) {
            const QString n = normalizeOverride(extra);
            if (!n.isEmpty() && !combined.contains(n))
                combined << n;
        }
    }
    r.effectiveOverrides = combined;

    const QString ovStr = formatWineDllOverrides(combined);
    if (nativeLoader)
        r.steamLaunchOption = QStringLiteral("./run_bepinex.sh %command%");
    else if (!ovStr.isEmpty())
        r.steamLaunchOption = QStringLiteral("WINEDLLOVERRIDES=\"%1\" %command%").arg(ovStr);
    else
        r.steamLaunchOption = QStringLiteral("%command%");

    const QString udRoot = steamUserDataRoot.isEmpty()
                               ? (QDir::homePath() + "/.local/share/Steam/userdata")
                               : steamUserDataRoot;
    r.currentSteamOption = readSteamLaunchOptions(udRoot, game.appId);
    r.steamLaunchWired = !ovStr.isEmpty()
                         && (r.currentSteamOption.contains(ovStr)
                             || (!r.wrapperScriptPath.isEmpty() && r.currentSteamOption.contains(r.wrapperScriptPath)));
    r.prefixPatched = r.prefixExists && isUserRegPatched(r.userRegPath, combined);

    // Discovery only knows a game runs on Proton once it has a prefix.
    const bool isWindowsGame = r.isProton || game.executable.endsWith(".exe", Qt::CaseInsensitive)
                               || (!game.installPath.isEmpty() && !QDir(game.installPath).entryList({"*.exe"}, QDir::Files).isEmpty());
    if (profile.isVanilla)
        r.summary = tr("The original game needs no setup.");
    else if (nativeLoader)
        r.summary = tr("This is the Linux version, which needs no Proton. Play with Mods starts it with mods; to do that from Steam too, copy the launch option.");
    else if (!isWindowsGame)
        r.summary = tr("This game runs without Proton, so there is nothing to set up.");
    else if (r.steamLaunchWired)
        r.summary = tr("The launch options in Steam are set up for mods.");
    else if (!r.prefixExists)
        r.summary = tr("Start the game once so Proton can set it up.");
    else if (combined.isEmpty())
        r.summary = tr("These mods need no Proton setup.");
    else if (r.prefixPatched)
        r.summary = tr("Proton is set up for mods.");
    else
        r.summary = tr("Click Wire Proton below.");

    return r;
}
