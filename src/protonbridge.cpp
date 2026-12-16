#include "protonbridge.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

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
    };
    return map;
}

QString normalizeOverride(const QString &raw) {
    QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (!trimmed.contains('='))
        trimmed += QStringLiteral("=n,b");
    const int eq = trimmed.indexOf('=');
    QString dll = trimmed.left(eq).trimmed().toLower();
    if (dll.endsWith(".dll"))
        dll.chop(4);
    const QString mode = trimmed.mid(eq + 1).trimmed().toLower();
    if (dll.isEmpty() || mode.isEmpty())
        return {};
    return dll + "=" + mode;
}

QString regModeForShort(const QString &shortMode) {
    if (shortMode == "n,b")
        return QStringLiteral("native,builtin");
    if (shortMode == "b,n")
        return QStringLiteral("builtin,native");
    if (shortMode == "n")
        return QStringLiteral("native");
    if (shortMode == "b")
        return QStringLiteral("builtin");
    return shortMode;
}

// Earlier versions marked their lines with comments; still stripped when found.
const QString kMarkerBegin = QStringLiteral("; --- modbox-dll-overrides-begin ---");
const QString kMarkerEnd = QStringLiteral("; --- modbox-dll-overrides-end ---");

QString overrideRecordPath(const QString &userRegPath) {
    return QFileInfo(userRegPath).absolutePath() + "/modbox-overrides.json";
}

QJsonObject readOverrideRecord(const QString &userRegPath) {
    QFile f(overrideRecordPath(userRegPath));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

bool writeAtomically(const QString &path, const QByteArray &contents, QString *error) {
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    if (out.open(QIODevice::WriteOnly) && out.write(contents) == contents.size() && out.commit())
        return true;
    if (error)
        *error = QStringLiteral("Cannot save %1: %2").arg(QFileInfo(path).fileName(), out.errorString());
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

} // namespace

QStringList ProtonBridge::detectDllOverridesFromFiles(const QStringList &relativeFiles, const QString &loaderType) {
    QSet<QString> found;
    const auto &known = knownInjectorDlls();

    for (const QString &rel : relativeFiles) {
        const QString base = QFileInfo(rel).fileName().toLower();
        if (known.contains(base))
            found.insert(known.value(base));
        if (rel.contains("BepInEx/", Qt::CaseInsensitive) || base == "doorstop_config.ini")
            found.insert(QStringLiteral("winhttp=n,b"));
        if (rel.contains("ue4ss", Qt::CaseInsensitive) || base == "ue4ss-settings.ini")
            found.insert(QStringLiteral("dwmapi=n,b"));
    }

    if (found.isEmpty()) {
        if (loaderType == "BepInEx")
            found.insert(QStringLiteral("winhttp=n,b"));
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

bool ProtonBridge::patchUserReg(const QString &userRegPath, const QStringList &overrides, QString *error) {
    QFile file(userRegPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Cannot open Proton user.reg: ") + userRegPath;
        return false;
    }
    const QString original = QString::fromLatin1(file.readAll());
    file.close();

    // Start from the user's own keys, so an override that is no longer needed goes away.
    OverrideSection section(revertedText(original, readOverrideRecord(userRegPath)));
    QJsonObject record;
    for (const QString &ov : overrides) {
        const QString norm = normalizeOverride(ov);
        const int eq = norm.indexOf('=');
        if (eq <= 0)
            continue;
        const QString dll = norm.left(eq);
        const QString wanted = QStringLiteral("\"%1\"").arg(regModeForShort(norm.mid(eq + 1)));
        const QString previous = section.value(dll);
        if (previous == wanted)
            continue;
        record.insert(dll, QJsonObject{{"set", wanted}, {"previous", previous}});
        section.set(dll, wanted);
    }

    // The record goes first: a crash in between must not lose the user's own value.
    if (!writeAtomically(overrideRecordPath(userRegPath), QJsonDocument(record).toJson(), error))
        return false;
    const QString patched = section.lines.join('\n');
    return patched == original || writeAtomically(userRegPath, patched.toLatin1(), error);
}

bool ProtonBridge::unpatchUserReg(const QString &userRegPath, QString *error) {
    QFile file(userRegPath);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Cannot open Proton user.reg: ") + userRegPath;
        return false;
    }
    const QString original = QString::fromLatin1(file.readAll());
    file.close();

    const QString reverted = revertedText(original, readOverrideRecord(userRegPath));
    if (reverted != original && !writeAtomically(userRegPath, reverted.toLatin1(), error))
        return false;
    QFile::remove(overrideRecordPath(userRegPath));
    return true;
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
    QDir().mkpath(QFileInfo(wrapperPath).absolutePath());
    const QString ovString = formatWineDllOverrides(overrides);

    QString script;
    script += "#!/usr/bin/env bash\n";
    script += "# Generated by Modbox for " + game.title + "\n";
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
            *error = QStringLiteral("Cannot write launch wrapper: ") + out.errorString();
        return false;
    }
    out.write(script.toUtf8());
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Cannot commit launch wrapper: ") + out.errorString();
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
    r.wrapperScriptPath = stateRoot + "/launchers/" + game.id + "-launch.sh";

    QStringList deployedFiles;
    if (!profile.isVanilla) {
        for (const ModEntry &m : profile.mods) {
            if (m.enabled)
                deployedFiles.append(m.files);
        }
    }

    bool hasOnDiskLoader = false;
    if (!profile.isVanilla && deployedFiles.isEmpty() && !game.installPath.isEmpty()) {
        if (game.loaderType == "BepInEx") {
            hasOnDiskLoader = QFileInfo::exists(game.installPath + "/winhttp.dll");
        } else if (game.loaderType == "Lovely") {
            hasOnDiskLoader = QFileInfo::exists(game.installPath + "/winmm.dll")
                              || QFileInfo::exists(game.installPath + "/version.dll");
        } else if (game.loaderType == "UE4SS") {
            hasOnDiskLoader = QFileInfo::exists(game.installPath + "/dwmapi.dll");
            if (!hasOnDiskLoader) {
                QDir root(game.installPath);
                for (const QString &sub : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                    if (QFileInfo::exists(root.filePath(sub + "/Binaries/Win64/dwmapi.dll"))) {
                        hasOnDiskLoader = true;
                        break;
                    }
                }
            }
        }
    }

    const bool hasLinuxBepInEx =
        !profile.isVanilla && !r.isProton
        && (deployedFiles.contains("run_bepinex.sh", Qt::CaseInsensitive)
            || deployedFiles.contains("libdoorstop.so", Qt::CaseInsensitive)
            || (!game.installPath.isEmpty() && QFileInfo::exists(game.installPath + "/run_bepinex.sh")));

    r.detectedDlls = (profile.isVanilla || hasLinuxBepInEx || (deployedFiles.isEmpty() && !hasOnDiskLoader))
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
    if (hasLinuxBepInEx)
        r.steamLaunchOption = QStringLiteral("./run_bepinex.sh %command%");
    else if (!ovStr.isEmpty())
        r.steamLaunchOption = QStringLiteral("WINEDLLOVERRIDES=\"%1\" %command%").arg(ovStr);
    else
        r.steamLaunchOption = QStringLiteral("%command%");

    const QString udRoot = steamUserDataRoot.isEmpty()
                               ? (QDir::homePath() + "/.local/share/Steam/userdata")
                               : steamUserDataRoot;
    r.currentSteamOption = readSteamLaunchOptions(udRoot, game.appId);
    r.steamLaunchWired = hasLinuxBepInEx
                             ? r.currentSteamOption.contains("run_bepinex.sh")
                             : (!ovStr.isEmpty()
                                && (r.currentSteamOption.contains(ovStr)
                                    || r.currentSteamOption.contains(r.wrapperScriptPath)));
    r.prefixPatched = r.prefixExists && isUserRegPatched(r.userRegPath, combined);

    if (profile.isVanilla) {
        r.summary = QStringLiteral("Vanilla profile active — no DLL overrides needed.");
    } else if (hasLinuxBepInEx) {
        r.summary = QStringLiteral("Native Linux BepInEx ready — click Play with Mods in Modbox, or set Steam Launch Options to: ./run_bepinex.sh %command%");
    } else if (!r.isProton) {
        r.summary = QStringLiteral("Native / non-Proton game — mods load directly without Wine overrides.");
    } else if (combined.isEmpty()) {
        r.summary = QStringLiteral("Proton prefix ready — no DLL injector overrides required.");
    } else if (r.prefixPatched) {
        r.summary = QStringLiteral("Proton prefix wired automatically — ready to launch from Steam or Omakade.");
    } else if (r.steamLaunchWired) {
        r.summary = QStringLiteral("Steam Launch Options already wired for this profile.");
    } else if (r.prefixExists) {
        r.summary = QStringLiteral("Click Wire Proton Prefix to inject DLL overrides automatically (no Steam edit needed).");
    } else {
        r.summary = QStringLiteral("Launch the game once to create its Proton prefix, or paste the Steam Launch Options below.");
    }

    return r;
}
