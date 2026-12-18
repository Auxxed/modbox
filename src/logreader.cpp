#include "logreader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

#include "deployer.h"
#include "gamediscovery.h"

namespace {

bool isInside(const QString &canonicalPath, const QString &canonicalRoot) {
    if (canonicalPath.isEmpty() || canonicalRoot.isEmpty())
        return false;
    return canonicalPath == canonicalRoot || canonicalPath.startsWith(canonicalRoot + "/");
}

QString sanitizeLogText(QString text) {
    static const QRegularExpression ansi(QStringLiteral("\\x1b\\[[0-9;?]*[ -/]*[@-~]|\\x1b\\][^\\x07\\x1b]*(?:\\x07|\\x1b\\\\)"));
    text.replace("\r\n", "\n");
    text.replace('\r', '\n');
    text.remove(ansi);
    QString clean;
    clean.reserve(text.size());
    for (const QChar c : text) {
        if (c == '\n' || c == '\t' || (!c.isNull() && c.category() != QChar::Other_Control))
            clean.append(c);
    }
    return clean;
}

} // namespace

QList<LoaderLogEntry> LogReader::discoverLogs(const GameEntry &game) {
    QList<LoaderLogEntry> found;
    QSet<QString> seen;

    const QString gameCanon = game.installPath.isEmpty() ? QString() : QFileInfo(game.installPath).canonicalFilePath();
    const QString prefixCanon = game.protonPrefix.isEmpty() ? QString() : QFileInfo(game.protonPrefix).canonicalFilePath();

    auto addIfSafe = [&](const QString &label, const QString &candidate, const QString &rootCanon) {
        if (candidate.isEmpty() || rootCanon.isEmpty())
            return;
        const QFileInfo fi(candidate);
        if (!fi.exists() || !fi.isFile())
            return;
        const QString canon = fi.canonicalFilePath();
        if (canon.isEmpty() || seen.contains(canon) || !isInside(canon, rootCanon))
            return;
        seen.insert(canon);
        found.append({label, canon, fi.size(), fi.lastModified()});
    };

    auto addInGame = [&](const QString &label, const QString &relative) {
        if (game.installPath.isEmpty())
            return;
        const QString resolved = game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, relative);
        addIfSafe(label, resolved, gameCanon);
    };

    auto addInPrefix = [&](const QString &label, const QString &relative) {
        if (game.protonPrefix.isEmpty())
            return;
        const QString resolved = game.protonPrefix + "/" + Deployer::resolveCaseInsensitivePath(game.protonPrefix, relative);
        addIfSafe(label, resolved, prefixCanon);
    };

    addInGame(QStringLiteral("BepInEx"), QStringLiteral("BepInEx/LogOutput.log"));
    addInGame(QStringLiteral("MelonLoader"), QStringLiteral("MelonLoader/Latest.log"));
    addInGame(QStringLiteral("GDWeave"), QStringLiteral("GDWeave/GDWeave.log"));
    if (const QString win64 = Deployer::findUnrealWin64Dir(game.installPath); !win64.isEmpty()) {
        addInGame(QStringLiteral("UE4SS"), win64 + "/ue4ss/UE4SS.log");
        addInGame(QStringLiteral("UE4SS"), win64 + "/UE4SS.log");
    }
    addInGame(QStringLiteral("UE4SS"), QStringLiteral("UE4SS.log"));

    // Unity's own log, which says why a game stopped before any loader could.
    if (const UnityBuild unity = GameDiscovery::inspectUnity(game.installPath); unity.isUnity) {
        const QString data = QFileInfo(unity.executable).completeBaseName() + "_Data";
        QFile info(game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, data + "/app.info"));
        if (info.open(QIODevice::ReadOnly) && info.size() < 4096) {
            const QStringList lines = QString::fromUtf8(info.readAll()).split('\n');
            const QString maker = lines.value(0).trimmed(), name = lines.value(1).trimmed();
            if (!maker.isEmpty() && !name.isEmpty() && !(maker + name).contains('/') && !maker.startsWith('.') && !name.startsWith('.')) {
                if (unity.nativeLinux) {
                    const QString config = qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + "/.config");
                    addIfSafe(QStringLiteral("Unity"), config + "/unity3d/" + maker + "/" + name + "/Player.log", QFileInfo(config).canonicalFilePath());
                } else {
                    addInPrefix(QStringLiteral("Unity"), "drive_c/users/steamuser/AppData/LocalLow/" + maker + "/" + name + "/Player.log");
                }
            }
        }
    }

    // Lovely (Balatro) writes timestamped logs under AppData/Roaming/Balatro/mods/lovely/log/.
    if (!game.protonPrefix.isEmpty() && game.loaderType == "Lovely") {
        const QString logDirPath = game.protonPrefix + "/"
                                   + Deployer::resolveCaseInsensitivePath(game.protonPrefix, "drive_c/users/steamuser/AppData/Roaming/Balatro/mods/lovely/log");
        const QDir logDir(logDirPath);
        if (logDir.exists()) {
            QFileInfoList logs = logDir.entryInfoList({"*.log"}, QDir::Files, QDir::Time);
            if (!logs.isEmpty())
                addIfSafe(QStringLiteral("Lovely"), logs.first().absoluteFilePath(), prefixCanon);
        }
    }

    // SMAPI (Stardew Valley) logs live in ~/.config/StardewValley/ErrorLogs/ (native Linux) or AppData/Roaming (Proton).
    if (game.loaderType == "SMAPI") {
        const QString homeCanon = QFileInfo(QDir::homePath()).canonicalFilePath();
        addIfSafe(QStringLiteral("SMAPI"), QDir::homePath() + "/.config/StardewValley/ErrorLogs/SMAPI-latest.txt", homeCanon);
        addInPrefix(QStringLiteral("SMAPI"), QStringLiteral("drive_c/users/steamuser/AppData/Roaming/StardewValley/ErrorLogs/SMAPI-latest.txt"));
    }

    // Cyberpunk 2077 (RED4ext & Cyber Engine Tweaks) logs.
    if (game.loaderType == "REDengine") {
        addInGame(QStringLiteral("RED4ext"), QStringLiteral("red4ext/logs/red4ext.log"));
        addInGame(QStringLiteral("Cyber Engine Tweaks"), QStringLiteral("bin/x64/plugins/cyber_engine_tweaks/cyber_engine_tweaks.log"));
    }

    // Return of Modding (Hell2Modding for Hades II): next to the game's program.
    if (game.loaderType == "ReturnOfModding") {
        addInGame(QStringLiteral("Return of Modding"), QStringLiteral("Ship/ReturnOfModding/LogOutput.log"));
        addInGame(QStringLiteral("Return of Modding"), QStringLiteral("ReturnOfModding/LogOutput.log"));
    }

    // xNVSE writes its log beside the game.
    if (game.loaderType == "CreationEngine")
        addInGame(QStringLiteral("xNVSE"), QStringLiteral("nvse.log"));

    // Baldur's Gate 3 Script Extender logs.
    if (game.loaderType == "BG3") {
        addInGame(QStringLiteral("BG3 Script Extender"), QStringLiteral("bin/ScriptExtender.log"));
        addInPrefix(QStringLiteral("BG3 Script Extender"),
                    QStringLiteral("drive_c/users/steamuser/AppData/Local/Larian Studios/Baldur's Gate 3/ScriptExtender/ScriptExtender.log"));
    }

    // Script extender logs in Proton's My Games folder.
    if (!game.protonPrefix.isEmpty()) {
        addInPrefix(QStringLiteral("SKSE"), QStringLiteral("drive_c/users/steamuser/Documents/My Games/Skyrim Special Edition/SKSE/skse64.log"));
        addInPrefix(QStringLiteral("SKSE"), QStringLiteral("drive_c/users/steamuser/Documents/My Games/Skyrim/SKSE/skse.log"));
        addInPrefix(QStringLiteral("F4SE"), QStringLiteral("drive_c/users/steamuser/Documents/My Games/Fallout4/F4SE/f4se.log"));
        addInPrefix(QStringLiteral("SFSE"), QStringLiteral("drive_c/users/steamuser/Documents/My Games/Starfield/SFSE/sfse.log"));
        addInPrefix(QStringLiteral("SFSE"), QStringLiteral("drive_c/users/steamuser/Documents/My Games/Starfield/SFSE/Logs/sfse.txt"));
    }

    std::stable_sort(found.begin(), found.end(), [](const LoaderLogEntry &a, const LoaderLogEntry &b) {
        return a.lastModified > b.lastModified;
    });
    return found;
}

QString LogReader::redactHome(const QString &text, const QString &homePath) {
    QString out = text;
    const QString cleanHome = QDir::cleanPath(homePath);
    if (!cleanHome.isEmpty() && cleanHome != "/") {
        out.replace(cleanHome, QStringLiteral("~"));
        QString winHome = cleanHome;
        winHome.replace('/', '\\');
        out.replace(winHome, QStringLiteral("~"), Qt::CaseInsensitive);
    }
    return out;
}

LoaderLogSnippet LogReader::readTail(const LoaderLogEntry &entry, int maxLines) {
    LoaderLogSnippet out;
    out.label = entry.label;
    out.path = entry.path;

    QFile file(entry.path);
    if (!file.open(QIODevice::ReadOnly))
        return out;

    const qint64 total = file.size();
    out.totalBytes = total;
    if (total > maxReadBytes) {
        file.seek(total - maxReadBytes);
        out.truncated = true;
    }
    const QByteArray raw = file.read(maxReadBytes);
    file.close();

    QString text = sanitizeLogText(QString::fromUtf8(raw));
    QStringList lines = text.split('\n');
    if (out.truncated && lines.size() > 1)
        lines.removeFirst(); // Drop partial first line after mid-file seek
    while (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();

    const int limit = std::max(1, maxLines);
    if (lines.size() > limit) {
        lines = lines.mid(lines.size() - limit);
        out.truncated = true;
    }
    out.text = lines.join('\n');
    out.ok = true;
    return out;
}
