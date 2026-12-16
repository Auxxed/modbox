#include "protonbridge.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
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

const QString kMarkerBegin = QStringLiteral("; --- modbox-dll-overrides-begin ---");
const QString kMarkerEnd = QStringLiteral("; --- modbox-dll-overrides-end ---");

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
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open Proton user.reg: ") + userRegPath;
        return false;
    }
    QString text = QString::fromUtf8(file.readAll());
    file.close();

    // Strip any prior Modbox-managed block cleanly before inserting fresh entries.
    const int beginIdx = text.indexOf(kMarkerBegin);
    if (beginIdx >= 0) {
        const int endIdx = text.indexOf(kMarkerEnd, beginIdx);
        if (endIdx >= 0) {
            int afterEnd = endIdx + kMarkerEnd.size();
            if (afterEnd < text.size() && text[afterEnd] == '\n')
                ++afterEnd;
            text.remove(beginIdx, afterEnd - beginIdx);
        }
    }

    QStringList blockLines;
    blockLines << kMarkerBegin;
    for (const QString &ov : overrides) {
        const QString norm = normalizeOverride(ov);
        const int eq = norm.indexOf('=');
        if (eq <= 0)
            continue;
        const QString dll = norm.left(eq);
        const QString mode = regModeForShort(norm.mid(eq + 1));
        blockLines << QStringLiteral("\"%1\"=\"%2\"").arg(dll, mode);
    }
    blockLines << kMarkerEnd;
    const QString block = blockLines.join('\n') + '\n';

    static const QRegularExpression sectionRe(QStringLiteral(R"(^\[Software\\\\Wine\\\\DllOverrides\][^\n]*\n)"),
                                              QRegularExpression::MultilineOption);
    const QRegularExpressionMatch m = sectionRe.match(text);
    if (m.hasMatch()) {
        text.insert(m.capturedEnd(), block);
    } else {
        if (!text.endsWith('\n'))
            text.append('\n');
        text.append("\n[Software\\\\Wine\\\\DllOverrides] 1700000000\n");
        text.append(block);
    }

    QSaveFile out(userRegPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot save Proton user.reg: ") + out.errorString();
        return false;
    }
    out.write(text.toUtf8());
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Atomic commit failed for user.reg: ") + out.errorString();
        return false;
    }
    return true;
}

bool ProtonBridge::unpatchUserReg(const QString &userRegPath, QString *error) {
    QFile file(userRegPath);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open Proton user.reg: ") + userRegPath;
        return false;
    }
    QString text = QString::fromUtf8(file.readAll());
    file.close();

    const int beginIdx = text.indexOf(kMarkerBegin);
    if (beginIdx < 0)
        return true;
    const int endIdx = text.indexOf(kMarkerEnd, beginIdx);
    if (endIdx < 0)
        return true;
    int afterEnd = endIdx + kMarkerEnd.size();
    if (afterEnd < text.size() && text[afterEnd] == '\n')
        ++afterEnd;
    text.remove(beginIdx, afterEnd - beginIdx);

    QSaveFile out(userRegPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot save Proton user.reg: ") + out.errorString();
        return false;
    }
    out.write(text.toUtf8());
    return out.commit();
}

bool ProtonBridge::isUserRegPatched(const QString &userRegPath, const QStringList &expectedOverrides) {
    QFile file(userRegPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    const QString text = QString::fromUtf8(file.readAll());
    const int beginIdx = text.indexOf(kMarkerBegin);
    const int endIdx = text.indexOf(kMarkerEnd, beginIdx >= 0 ? beginIdx : 0);
    if (beginIdx < 0 || endIdx < 0)
        return false;
    const QString section = text.mid(beginIdx, endIdx - beginIdx);
    for (const QString &ov : expectedOverrides) {
        const QString norm = normalizeOverride(ov);
        const int eq = norm.indexOf('=');
        if (eq <= 0)
            continue;
        const QString expectedLine = QStringLiteral("\"%1\"=\"%2\"")
                                         .arg(norm.left(eq), regModeForShort(norm.mid(eq + 1)));
        if (!section.contains(expectedLine))
            return false;
    }
    return !expectedOverrides.isEmpty();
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

    r.detectedDlls = profile.isVanilla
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
    if (!ovStr.isEmpty())
        r.steamLaunchOption = QStringLiteral("WINEDLLOVERRIDES=\"%1\" %command%").arg(ovStr);
    else
        r.steamLaunchOption = QStringLiteral("%command%");

    const QString udRoot = steamUserDataRoot.isEmpty()
                               ? (QDir::homePath() + "/.local/share/Steam/userdata")
                               : steamUserDataRoot;
    r.currentSteamOption = readSteamLaunchOptions(udRoot, game.appId);
    r.steamLaunchWired = !ovStr.isEmpty()
                         && (r.currentSteamOption.contains(ovStr)
                             || r.currentSteamOption.contains(r.wrapperScriptPath));
    r.prefixPatched = r.prefixExists && isUserRegPatched(r.userRegPath, combined);

    if (profile.isVanilla) {
        r.summary = QStringLiteral("Vanilla profile active — no DLL overrides needed.");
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
