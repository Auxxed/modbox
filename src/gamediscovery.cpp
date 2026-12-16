#include "gamediscovery.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>
#include <QtEndian>
#include <functional>

namespace {

struct KnownGameInfo {
    QString thunderstoreSlug;
    QString nexusDomain;
    QString defaultLoader;
    bool hasSteamWorkshop = false;
    bool antiCheatOrOnline = false;
};

const QHash<QString, KnownGameInfo> &knownBySteamAppId() {
    // Verified mod hubs: Thunderstore, Nexus Mods, Steam Workshop, or online/anti-cheat flag.
    static const QHash<QString, KnownGameInfo> map = {
        {"2379780", {"balatro", "balatro", "Lovely", false, false}},
        {"1966720", {"lethal-company", "lethalcompany", "BepInEx", false, false}},
        {"632360", {"riskofrain2", "riskofrain2", "BepInEx", false, false}},
        {"892970", {"valheim", "valheim", "BepInEx", false, false}},
        {"1623730", {"palworld", "palworld", "UnrealPak", false, false}},
        {"1599600", {"", "plateup", "BepInEx", true, false}},
        {"1794680", {"", "vampiresurvivors", "BepInEx", false, false}},
        {"1627720", {"", "liesofp", "UnrealPak", false, false}},
        {"2881650", {"content-warning", "contentwarning", "BepInEx", false, false}},
        {"3241660", {"repo", "repo", "BepInEx", false, false}},
        {"1366540", {"dyson-sphere-program", "dysonsphereprogram", "BepInEx", false, false}},
        {"264710", {"subnautica", "subnautica", "BepInEx", false, false}},
        {"493520", {"gtfo", "gtfo", "BepInEx", false, false}},
        {"367520", {"", "hollowknight", "BepInEx", false, false}},
        {"1030300", {"hollow-knight-silksong", "hollowknightsilksong", "BepInEx", false, false}},
        {"1229490", {"ultrakill", "ultrakill", "BepInEx", false, false}},
        {"1557740", {"rounds", "rounds", "BepInEx", false, false}},
        {"794260", {"outward", "outward", "BepInEx", false, false}},
        {"1621690", {"core-keeper", "corekeeper", "BepInEx", false, false}},
        {"450540", {"h3vr", "h3vr", "BepInEx", false, false}},
        {"1237970", {"northstar", "titanfall2", "ASI/DLL", false, false}},
        {"1091500", {"", "cyberpunk2077", "REDengine", false, false}},
        {"292030", {"", "witcher3", "REDengine", false, false}},
        {"489830", {"", "skyrimspecialedition", "ASI/DLL", false, false}},
        {"377160", {"", "fallout4", "ASI/DLL", false, false}},
        {"1086940", {"", "baldursgate3", "Generic", false, false}},
        {"413150", {"", "stardewvalley", "Generic", false, false}},
        {"1245620", {"", "eldenring", "ASI/DLL", false, false}},
        {"1942280", {"brotato", "brotato", "Generic", true, false}},
        {"1092790", {"inscryption", "inscryption", "BepInEx", false, false}},
        {"646570", {"", "slaythespire", "Generic", true, false}},
        // Online / Anti-cheat titles (not moddable on standard servers)
        {"730", {"", "", "Generic", false, true}},
        {"1422450", {"", "", "Generic", false, true}},
        {"2694490", {"", "", "Generic", false, true}},
        {"359550", {"", "", "Generic", false, true}},
    };
    return map;
}

const QHash<QString, KnownGameInfo> &knownByNormalizedTitle() {
    static const QHash<QString, KnownGameInfo> map = {
        {"balatro", {"balatro", "balatro", "Lovely", false, false}},
        {"lethalcompany", {"lethal-company", "lethalcompany", "BepInEx", false, false}},
        {"riskofrain2", {"riskofrain2", "riskofrain2", "BepInEx", false, false}},
        {"valheim", {"valheim", "valheim", "BepInEx", false, false}},
        {"palworld", {"palworld", "palworld", "UnrealPak", false, false}},
        {"plateup", {"", "plateup", "BepInEx", true, false}},
        {"vampiresurvivors", {"", "vampiresurvivors", "BepInEx", false, false}},
        {"liesofp", {"", "liesofp", "UnrealPak", false, false}},
        {"thewitcher3", {"", "witcher3", "REDengine", false, false}},
        {"witcher3", {"", "witcher3", "REDengine", false, false}},
        {"cyberpunk2077", {"", "cyberpunk2077", "REDengine", false, false}},
        {"control", {"", "control", "ASI/DLL", false, false}},
        {"controlresonant", {"", "controlresonant", "ASI/DLL", false, false}},
        {"mortalshell2", {"", "mortalshell2", "UnrealPak", false, false}},
        {"mortalshellii", {"", "mortalshell2", "UnrealPak", false, false}},
        {"thebloodofdawnwalker", {"", "thebloodofdawnwalker", "UnrealPak", false, false}},
        {"bloodofdawnwalker", {"", "thebloodofdawnwalker", "UnrealPak", false, false}},
        {"phantombladezero", {"", "phantombladezero", "UnrealPak", false, false}},
        {"onimushawayofthesword", {"", "onimushawayofthesword", "ASI/DLL", false, false}},
        {"valormortis", {"", "valormortis", "UnrealPak", false, false}},
        {"princeofpersiathelostcrown", {"", "princeofpersiathelostcrown", "BepInEx", false, false}},
        {"thewolfamongus", {"", "thewolfamongus", "Generic", false, false}},
        {"postalbraindamaged", {"", "postalbraindamaged", "BepInEx", false, false}},
        {"gtasanandreas", {"", "gtasanandreas", "Recomp", false, false}},
        {"gtasaps2recompiled", {"", "gtasanandreas", "Recomp", false, false}},
        {"zelda64recomp", {"", "majorasmask", "Recomp", false, false}},
        {"unleashedrecomp", {"", "sonicunleashed", "Recomp", false, false}},
        // Online / Anti-cheat
        {"fortnite", {"", "", "UnrealPak", false, true}},
        {"counterstrike2", {"", "", "Generic", false, true}},
        {"deadlock", {"", "", "Generic", false, true}},
        {"pathofexile2", {"", "", "Generic", false, true}},
    };
    return map;
}

QString normalizeTitleKey(const QString &title) {
    QString out;
    for (const QChar c : title.toLower()) {
        if (c.isLetterOrNumber())
            out.append(c);
    }
    return out;
}

const QHash<QString, QString> &cachedThunderstoreCommunities() {
    // Reload when the cache file appears or is refreshed.
    static QHash<QString, QString> map;
    static QString cachedPath;
    static QDateTime cachedMtime;

    const QStringList candidates = {
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/cache/thunderstore-communities.json",
        QDir::homePath() + "/.local/share/modbox/cache/thunderstore-communities.json",
    };
    for (const QString &path : candidates) {
        const QFileInfo fi(path);
        if (!fi.exists())
            continue;
        if (path == cachedPath && fi.lastModified() == cachedMtime && !map.isEmpty())
            return map;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QHash<QString, QString> parsed;
        for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array()) {
            const QJsonObject obj = v.toObject();
            const QString id = obj.value("identifier").toString();
            const QString name = obj.value("name").toString();
            if (!id.isEmpty() && !name.isEmpty())
                parsed.insert(normalizeTitleKey(name), id);
        }
        if (!parsed.isEmpty()) {
            map = std::move(parsed);
            cachedPath = path;
            cachedMtime = fi.lastModified();
            break;
        }
    }
    return map;
}

QString parseAcfValue(const QString &text, const QString &key) {
    const QRegularExpression re(QStringLiteral("\"%1\"\\s+\"([^\"]*)\"").arg(QRegularExpression::escape(key)),
                                QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(text);
    return m.hasMatch() ? m.captured(1) : QString();
}

QString findProtonPrefix(const QStringList &steamLibraries, const QString &appId) {
    if (appId.isEmpty())
        return {};
    for (const QString &lib : steamLibraries) {
        const QString pfx = lib + "/steamapps/compatdata/" + appId + "/pfx";
        if (QDir(pfx).exists())
            return pfx;
    }
    return {};
}

QString parseLutrisYamlField(const QString &yamlPath, const QString &fieldName) {
    QFile f(yamlPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    // YAML wraps long values: lines indented deeper than the key continue it.
    const QRegularExpression re(QStringLiteral("^([ \\t]*)%1:[ \\t]*(\\S.*(?:\\n\\1[ \\t]+\\S.*)*)$")
                                    .arg(QRegularExpression::escape(fieldName)),
                                QRegularExpression::MultilineOption);
    const QRegularExpressionMatch m = re.match(QString::fromUtf8(f.readAll()));
    if (!m.hasMatch())
        return {};
    static const QRegularExpression foldRe(QStringLiteral("\\s*\\n\\s*"));
    QString val = m.captured(2).trimmed().replace(foldRe, QStringLiteral(" "));
    if ((val.startsWith('\'') && val.endsWith('\'')) || (val.startsWith('"') && val.endsWith('"')))
        val = val.mid(1, val.size() - 2);
    return val;
}

QString resolveGameRootFromExeDir(const QString &exeDir) {
    QDir d(exeDir);
    if (!d.exists())
        return exeDir;
    // Unreal's shipping exe is at <root>/<Project>/Binaries/Win64.
    const QString unrealRoot = QDir::cleanPath(d.absoluteFilePath("../../.."));
    if (d.dirName().startsWith("Win") && QDir::cleanPath(d.absoluteFilePath("..")).endsWith("/Binaries")
        && d.exists("../../Content/Paks"))
        return unrealRoot;
    // Walk up past Binaries/Win64 or bin/x64 or platform/steam if parent contains Engine/ or Content/Paks.
    QDir probe = d;
    for (int depth = 0; depth < 3; ++depth) {
        if (probe.exists("Engine") || probe.exists("BepInEx") || probe.exists("r6") || probe.exists("bin"))
            return QDir::cleanPath(probe.absolutePath());
        if (!probe.cdUp())
            break;
    }
    return QDir::cleanPath(exeDir);
}

QString findLutrisYaml(const QString &lutrisDbPath, const QString &configPath) {
    if (configPath.isEmpty())
        return {};
    const QString dbDir = QFileInfo(lutrisDbPath).absolutePath();
    const QStringList candidates = {
        dbDir + "/games/" + configPath + ".yml",
        QDir::homePath() + "/.local/share/lutris/games/" + configPath + ".yml",
        QDir::homePath() + "/.config/lutris/games/" + configPath + ".yml",
    };
    for (const QString &c : candidates) {
        if (QFileInfo::exists(c))
            return c;
    }
    return {};
}

struct ShortcutRecord {
    QString appName;
    QString startDir;
    QString exe;
    bool hasAppId = false;
    quint32 appId = 0;
};

// Parse Steam's binary VDF shortcuts.vdf per entry so a missing field on one shortcut never shifts others.
QList<ShortcutRecord> parseBinaryShortcutsVdf(const QByteArray &raw) {
    QList<ShortcutRecord> records;
    qsizetype pos = 0;
    auto readCString = [&](QByteArray *out) -> bool {
        const qsizetype nul = raw.indexOf('\x00', pos);
        if (nul < 0)
            return false;
        if (out)
            *out = raw.mid(pos, nul - pos);
        pos = nul + 1;
        return true;
    };

    std::function<bool(int, ShortcutRecord *)> readMap = [&](int depth, ShortcutRecord *rec) -> bool {
        while (pos < raw.size()) {
            const quint8 type = static_cast<quint8>(raw[pos++]);
            if (type == 0x08) // End of current map
                return true;
            QByteArray key;
            if (!readCString(&key))
                return false;
            const QByteArray keyLower = key.toLower();
            switch (type) {
            case 0x00: { // Nested map
                if (depth == 0 && keyLower == "shortcuts") {
                    if (!readMap(depth + 1, nullptr))
                        return false;
                } else if (depth == 1) {
                    ShortcutRecord entry;
                    if (!readMap(depth + 1, &entry))
                        return false;
                    records.append(entry);
                } else {
                    if (!readMap(depth + 1, nullptr))
                        return false;
                }
                break;
            }
            case 0x01: { // UTF-8 string
                QByteArray val;
                if (!readCString(&val))
                    return false;
                if (rec) {
                    if (keyLower == "appname")
                        rec->appName = QString::fromUtf8(val);
                    else if (keyLower == "startdir")
                        rec->startDir = QString::fromUtf8(val);
                    else if (keyLower == "exe")
                        rec->exe = QString::fromUtf8(val);
                }
                break;
            }
            case 0x02: { // 32-bit little-endian integer
                if (pos + 4 > raw.size())
                    return false;
                const quint32 num = qFromLittleEndian<quint32>(raw.constData() + pos);
                pos += 4;
                if (rec && keyLower == "appid") {
                    rec->hasAppId = true;
                    rec->appId = num;
                }
                break;
            }
            case 0x03:
            case 0x04:
            case 0x06:
                if (pos + 4 > raw.size())
                    return false;
                pos += 4;
                break;
            case 0x07:
                if (pos + 8 > raw.size())
                    return false;
                pos += 8;
                break;
            default:
                return false;
            }
        }
        return true;
    };

    readMap(0, nullptr);
    return records;
}

QList<GameEntry> scanSteamShortcutsVdf(const QString &steamRoot, const QStringList &libraries) {
    QList<GameEntry> results;
    QDir userdata(steamRoot + "/userdata");
    if (!userdata.exists())
        return results;

    for (const QString &uid : userdata.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile f(userdata.filePath(uid + "/config/shortcuts.vdf"));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QList<ShortcutRecord> shortcuts = parseBinaryShortcutsVdf(f.readAll());
        for (const ShortcutRecord &sc : shortcuts) {
            const QString title = sc.appName.trimmed();
            QString startDir = sc.startDir.trimmed();
            QString exe = sc.exe.trimmed();
            startDir.remove('"');
            exe.remove('"');
            if (title.isEmpty())
                continue;
            QString installDir = QDir(startDir).exists() ? startDir : QFileInfo(exe).absolutePath();
            installDir = resolveGameRootFromExeDir(installDir);
            if (installDir.isEmpty() || !QDir(installDir).exists())
                continue;

            GameEntry g;
            g.id = GameDiscovery::makeGameId("steam-shortcut", title);
            g.title = title;
            g.source = QStringLiteral("Steam");
            g.installPath = installDir;
            g.executable = exe;
            g.isProton = exe.endsWith(".exe", Qt::CaseInsensitive);
            if (g.isProton && sc.hasAppId)
                g.protonPrefix = findProtonPrefix(libraries, QString::number(sc.appId));
            GameDiscovery::enrichMetadata(&g);
            results.append(g);
        }
    }
    return results;
}

QString slugify(const QString &input) {
    QString out;
    bool lastDash = false;
    for (const QChar c : input.toLower()) {
        if (c.isLetterOrNumber()) {
            out.append(c);
            lastDash = false;
        } else if (!lastDash && !out.isEmpty()) {
            out.append('-');
            lastDash = true;
        }
    }
    while (out.endsWith('-'))
        out.chop(1);
    return out.isEmpty() ? QStringLiteral("game") : out;
}

} // namespace

DiscoveryPaths DiscoveryPaths::defaults() {
    DiscoveryPaths paths;
    const QString home = QDir::homePath();

#if defined(Q_OS_WIN)
    const QString regSteam = QSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Valve\\Steam"), QSettings::NativeFormat)
                                 .value(QStringLiteral("SteamPath"))
                                 .toString();
    const QStringList steamCandidates = {
        regSteam,
        QStringLiteral("C:/Program Files (x86)/Steam"),
        QStringLiteral("C:/Program Files/Steam"),
    };
    for (const QString &cand : steamCandidates) {
        if (!cand.isEmpty() && QDir(cand).exists()) {
            paths.steamRoot = QDir::cleanPath(cand);
            break;
        }
    }
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString roaming = QFileInfo(appData).absolutePath();
    paths.heroicInstalledJson = roaming + "/heroic/legendaryConfig/legendary/installed.json";
#elif defined(Q_OS_MACOS)
    const QString macSteam = home + "/Library/Application Support/Steam";
    if (QDir(macSteam).exists())
        paths.steamRoot = macSteam;
    paths.heroicInstalledJson = home + "/Library/Application Support/heroic/legendaryConfig/legendary/installed.json";
#else
    const QStringList steamCandidates = {
        home + "/.local/share/Steam",
        home + "/.steam/steam",
        home + "/.steam/debian-installation",
        home + "/.var/app/com.valvesoftware.Steam/.local/share/Steam",
        home + "/snap/steam/common/.local/share/Steam",
    };
    paths.steamRoot = steamCandidates.first();
    for (const QString &cand : steamCandidates) {
        if (QDir(cand).exists()) {
            const QString canon = QFileInfo(cand).canonicalFilePath();
            paths.steamRoot = canon.isEmpty() ? cand : canon;
            break;
        }
    }

    paths.omakadeDb = home + "/.local/share/omakade/library.sqlite3";

    const QStringList heroicCandidates = {
        home + "/.config/heroic/legendaryConfig/legendary/installed.json",
        home + "/.var/app/com.heroicgameslauncher.hgl/config/heroic/legendaryConfig/legendary/installed.json",
    };
    paths.heroicInstalledJson = heroicCandidates.first();
    for (const QString &cand : heroicCandidates) {
        if (QFileInfo::exists(cand)) {
            paths.heroicInstalledJson = cand;
            break;
        }
    }

    const QStringList lutrisCandidates = {
        home + "/.local/share/lutris/pga.db",
        home + "/.var/app/net.lutris.Lutris/data/lutris/pga.db",
    };
    paths.lutrisDb = lutrisCandidates.first();
    for (const QString &cand : lutrisCandidates) {
        if (QFileInfo::exists(cand)) {
            paths.lutrisDb = cand;
            break;
        }
    }
#endif

    QString dataRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dataRoot.isEmpty())
        dataRoot = home + "/.local/share/modbox";
    paths.customGamesJson = dataRoot + "/custom-games.json";
    return paths;
}

QString GameDiscovery::makeGameId(const QString &source, const QString &rawKey) {
    return slugify(source) + "-" + slugify(rawKey);
}

bool GameDiscovery::isRuntimeOrToolApp(const QString &appId, const QString &name) {
    static const QSet<QString> runtimeIds = {
        "228980",  // Steamworks Common Redistributables
        "1070560", // Steam Linux Runtime 1.0 (scout)
        "1391110", // Steam Linux Runtime 2.0 (soldier)
        "1628350", // Steam Linux Runtime 3.0 (sniper)
        "4183110", // Steam Linux Runtime 4.0
        "1493710", // Proton Experimental
        "2180100", // Proton Hotfix
        "2805730", // Proton 9.0
        "2348590", // Proton 8.0
        "1887720", // Proton 7.0
        "1420170", // Proton 6.3
    };
    if (runtimeIds.contains(appId))
        return true;
    const QString lower = name.toLower();
    return lower.startsWith("proton ") || lower.startsWith("steam linux runtime")
        || lower.contains("steamworks common redistributables")
        || lower.startsWith("steamplay");
}

QStringList GameDiscovery::parseSteamLibraryPaths(const QString &vdfPath, const QString &defaultSteamRoot) {
    QStringList libs;
    if (!defaultSteamRoot.isEmpty() && QDir(defaultSteamRoot).exists())
        libs << QDir::cleanPath(defaultSteamRoot);

    QFile file(vdfPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return libs;

    const QString text = QString::fromUtf8(file.readAll());
    static const QRegularExpression pathRe(QStringLiteral("\"path\"\\s+\"([^\"]+)\""));
    auto it = pathRe.globalMatch(text);
    while (it.hasNext()) {
        QString candidate = it.next().captured(1);
        candidate.replace("\\\\", "/");
        candidate = QDir::cleanPath(candidate);
        if (!candidate.isEmpty() && !libs.contains(candidate) && QDir(candidate).exists())
            libs << candidate;
    }
    return libs;
}

QString GameDiscovery::detectLoaderType(const QString &installPath, const QString &title) {
    const QString lowerTitle = title.toLower();
    if (lowerTitle.contains("recomp") || lowerTitle.contains("recompiled"))
        return QStringLiteral("Recomp");

    QDir dir(installPath);
    if (!dir.exists())
        return QStringLiteral("Generic");

    const QStringList topEntries = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
    for (const QString &entry : topEntries) {
        const QString lower = entry.toLower();
        if (lower == "bepinex" || lower == "unityplayer.dll" || lower == "unitycrashhandler64.exe"
            || lower.endsWith("_data")) {
            return QStringLiteral("BepInEx");
        }
        if (lower == "red4ext" || lower == "archive" || lower == "r6") {
            if (dir.exists("r6") || dir.exists("bin/x64/witcher3.exe"))
                return QStringLiteral("REDengine");
        }
        if (lower == "recomp" || lower.contains("recomp"))
            return QStringLiteral("Recomp");
    }

    // Check for Unreal Engine structure: <Project>/Content/Paks or Engine/Binaries
    if (dir.exists("Engine")) {
        for (const QString &sub : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (sub == "Engine")
                continue;
            if (QDir(dir.filePath(sub + "/Content/Paks")).exists()) {
                if (QDir(dir.filePath(sub + "/Binaries/Win64/ue4ss")).exists()
                    || QDir(dir.filePath(sub + "/Binaries/Win64/Mods")).exists()) {
                    return QStringLiteral("UE4SS");
                }
                return QStringLiteral("UnrealPak");
            }
        }
    }

    // Check for ASI/DLL moddable games or scripts folder
    if (dir.exists("scripts") || dir.exists("plugins") || dir.exists("mods")) {
        for (const QString &entry : topEntries) {
            if (entry.endsWith(".exe", Qt::CaseInsensitive))
                return QStringLiteral("ASI/DLL");
        }
    }

    return QStringLiteral("Generic");
}

QString GameDiscovery::resolveGameRoot(const QString &installPath) {
    auto hasExe = [](const QString &path) {
        return !QDir(path).entryList({"*.exe"}, QDir::Files).isEmpty();
    };
    // Unreal and Unity folders are recognisable even when the exe sits deeper.
    auto looksLikeGame = [&](const QString &path) {
        const QDir dir(path);
        if (hasExe(path) || dir.exists("Engine") || !dir.entryList({"*_Data"}, QDir::Dirs).isEmpty())
            return true;
        const QStringList subs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        return std::any_of(subs.cbegin(), subs.cend(), [&](const QString &sub) { return dir.exists(sub + "/Content/Paks"); });
    };
    QString root = installPath;
    for (int depth = 0; depth < 2; ++depth) {
        if (looksLikeGame(root))
            return root;
        QStringList candidates;
        for (const QString &sub : QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString lower = sub.toLower();
            if (lower.contains("redist") || lower == "support" || lower == "directx" || lower == "engine"
                || lower == "bin" || lower == "binaries")
                continue;
            if (hasExe(root + "/" + sub))
                candidates << sub;
        }
        // More than one folder with programs in it is ambiguous, so leave the path alone.
        if (candidates.size() != 1)
            return root;
        root += "/" + candidates.first();
    }
    return root;
}

UnityBuild GameDiscovery::inspectUnity(const QString &gameRoot) {
    UnityBuild build;
    const QDir root(gameRoot);
    for (const QString &dataDir : root.entryList({"*_Data"}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString base = dataDir.left(dataDir.size() - 5);
        for (const QString &name : {base + ".exe", base + ".x86_64", base + ".x86", base}) {
            QFile exe(root.filePath(name));
            if (!QFileInfo(exe).isFile() || !exe.open(QIODevice::ReadOnly))
                continue;
            build.isUnity = true;
            build.executableName = name;
            const QByteArray head = exe.read(4096);
            if (head.startsWith("\x7f" "ELF")) {
                // Native Linux builds can still be named .exe, so trust the header.
                build.nativeLinux = true;
                build.is32Bit = head.size() > 4 && head[4] == 1;
            } else if (head.startsWith("MZ") && head.size() >= 64) {
                const quint32 pe = qFromLittleEndian<quint32>(head.constData() + 60);
                if (pe + 6 <= quint32(head.size()) && head.mid(pe, 4) == QByteArray("PE\0\0", 4))
                    build.is32Bit = qFromLittleEndian<quint16>(head.constData() + pe + 4) == 0x014c;
            }
            build.il2cpp = QDir(root.filePath(dataDir + "/il2cpp_data")).exists()
                           || root.exists("GameAssembly.dll") || root.exists("GameAssembly.so");
            return build;
        }
    }
    return build;
}

void GameDiscovery::enrichMetadata(GameEntry *game) {
    if (!game)
        return;

    if (game->loaderType != "SwitchMod" && game->loaderType != "Emulator" && game->loaderType != "Recomp")
        game->installPath = resolveGameRoot(game->installPath);

    const auto &byId = knownBySteamAppId();
    const auto &byTitle = knownByNormalizedTitle();

    KnownGameInfo info;
    bool matched = false;
    if (!game->appId.isEmpty() && byId.contains(game->appId)) {
        info = byId.value(game->appId);
        matched = true;
    } else {
        const QString norm = normalizeTitleKey(game->title);
        if (byTitle.contains(norm)) {
            info = byTitle.value(norm);
            matched = true;
        }
    }

    const QString detected = detectLoaderType(game->installPath, game->title);
    if (game->loaderType.isEmpty() || game->loaderType == "Generic") {
        if (detected != "Generic")
            game->loaderType = detected;
        else if (matched && !info.defaultLoader.isEmpty())
            game->loaderType = info.defaultLoader;
        else
            game->loaderType = QStringLiteral("Generic");
    }

    if (matched) {
        if (game->thunderstoreSlug.isEmpty())
            game->thunderstoreSlug = info.thunderstoreSlug;
        if (game->nexusDomain.isEmpty())
            game->nexusDomain = info.nexusDomain;
    }

    // Auto-match ANY discovered game against the live 398-community Thunderstore cache!
    const bool antiCheat = matched && info.antiCheatOrOnline;
    if (!antiCheat && game->thunderstoreSlug.isEmpty()) {
        const QString norm = normalizeTitleKey(game->title);
        const auto &tsMap = cachedThunderstoreCommunities();
        if (tsMap.contains(norm))
            game->thunderstoreSlug = tsMap.value(norm);
    }

    // Polish lowercase game titles (e.g. "crimson moon" -> "Crimson Moon").
    if (!game->title.isEmpty() && game->title == game->title.toLower()) {
        QStringList words = game->title.split(' ', Qt::SkipEmptyParts);
        for (QString &w : words)
            w[0] = w[0].toUpper();
        game->title = words.join(' ');
    }

    // Classify whether this game has mods available so the sidebar can split cleanly.
    const bool hasTs = !game->thunderstoreSlug.isEmpty();
    const bool hasNexus = !game->nexusDomain.isEmpty();
    const bool hasWorkshop = matched && info.hasSteamWorkshop;

    if (antiCheat) {
        game->modsAvailable = false;
        game->modHubLabel = QStringLiteral("Online / Anti-cheat");
    } else if (hasTs && hasNexus) {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("1-click mods + Nexus");
    } else if (hasTs) {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("1-click mods");
    } else if (hasWorkshop && hasNexus) {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("Workshop + Nexus");
    } else if (hasWorkshop) {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("Steam Workshop");
    } else if (hasNexus) {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("Nexus Mods");
    } else if (game->loaderType == "Recomp") {
        game->modsAvailable = true;
        game->modHubLabel = QStringLiteral("Recomp mods");
    } else if (game->loaderType == "SwitchMod" || game->loaderType == "Emulator") {
        game->modsAvailable = false;
        game->modHubLabel = QStringLiteral("Console / Emulator");
    } else {
        game->modsAvailable = false;
        game->modHubLabel = QStringLiteral("No mod hub yet");
    }

    if (game->activeProfile.isEmpty())
        game->activeProfile = QStringLiteral("Default");
}

QString findSteamCoverImage(const QString &steamRoot, const QString &appId, bool wantHero) {
    if (steamRoot.isEmpty() || appId.isEmpty())
        return {};
    const QString cache = steamRoot + "/appcache/librarycache";
    const QString subDir = cache + "/" + appId;
    const QStringList directCandidates = wantHero
        ? QStringList{
              subDir + "/library_hero.jpg",
              subDir + "/library_header.jpg",
              subDir + "/header.jpg",
              cache + "/" + appId + "_library_hero.jpg",
              cache + "/" + appId + "_header.jpg",
          }
        : QStringList{
              subDir + "/library_600x900.jpg",
              subDir + "/library_capsule.jpg",
              subDir + "/library_header.jpg",
              subDir + "/header.jpg",
              cache + "/" + appId + "_library_600x900.jpg",
              cache + "/" + appId + "_header.jpg",
          };
    for (const QString &p : directCandidates) {
        if (QFileInfo::exists(p))
            return p;
    }
    // Modern Steam also nests localized art under <appid>/<sha1>/library_header.jpg or library_capsule.jpg.
    QDir d(subDir);
    if (d.exists()) {
        const QStringList nestedNames = wantHero
            ? QStringList{"library_hero.jpg", "library_header.jpg", "header.jpg"}
            : QStringList{"library_capsule.jpg", "library_600x900.jpg", "library_header.jpg", "header.jpg"};
        for (const QString &child : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            for (const QString &fileName : nestedNames) {
                const QString cand = d.filePath(child + "/" + fileName);
                if (QFileInfo::exists(cand))
                    return cand;
            }
        }
        // Fallback: any jpg inside <appid>/ (skipping *_blur.jpg).
        for (const QString &jpg : d.entryList({"*.jpg", "*.png"}, QDir::Files)) {
            if (!jpg.contains("blur", Qt::CaseInsensitive) && !jpg.contains("logo", Qt::CaseInsensitive))
                return d.filePath(jpg);
        }
    }
    return {};
}

QList<GameEntry> GameDiscovery::scanSteam(const QString &steamRoot) {
    QList<GameEntry> results;
    if (steamRoot.isEmpty() || !QDir(steamRoot).exists())
        return results;

    const QString vdfPath = steamRoot + "/steamapps/libraryfolders.vdf";
    const QStringList libraries = parseSteamLibraryPaths(vdfPath, steamRoot);

    for (const QString &lib : libraries) {
        QDir steamapps(lib + "/steamapps");
        const QStringList manifests = steamapps.entryList({"appmanifest_*.acf"}, QDir::Files);
        for (const QString &acfName : manifests) {
            QFile file(steamapps.filePath(acfName));
            if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
                continue;
            const QString content = QString::fromUtf8(file.readAll());
            const QString appId = parseAcfValue(content, "appid");
            const QString name = parseAcfValue(content, "name");
            const QString installDir = parseAcfValue(content, "installdir");
            if (appId.isEmpty() || name.isEmpty() || installDir.isEmpty())
                continue;
            if (isRuntimeOrToolApp(appId, name))
                continue;

            const QString fullInstallPath = QDir::cleanPath(steamapps.filePath("common/" + installDir));
            if (!QDir(fullInstallPath).exists())
                continue;

            GameEntry game;
            game.id = makeGameId("steam", appId);
            game.title = name;
            game.source = QStringLiteral("Steam");
            game.appId = appId;
            game.installPath = fullInstallPath;
            game.protonPrefix = findProtonPrefix(libraries, appId);
            game.isProton = !game.protonPrefix.isEmpty();
            game.coverPath = findSteamCoverImage(steamRoot, appId, false);
            game.heroCoverPath = findSteamCoverImage(steamRoot, appId, true);
            enrichMetadata(&game);
            results.append(game);
        }
    }
    results.append(scanSteamShortcutsVdf(steamRoot, libraries));
    return results;
}

QList<GameEntry> GameDiscovery::scanOmakade(const QString &dbPath, const QString &steamRoot) {
    QList<GameEntry> results;
    if (dbPath.isEmpty() || !QFileInfo::exists(dbPath))
        return results;

    const QString connName = QStringLiteral("modbox-omakade-") + QUuid::createUuid().toString(QUuid::Id128);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connName);
        db.setDatabaseName(dbPath);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        if (!db.open()) {
            db.close();
        } else {
            const QStringList steamLibs = parseSteamLibraryPaths(steamRoot + "/steamapps/libraryfolders.vdf", steamRoot);

            // Steam + non-Steam installations tracked by Omakade
            QSqlQuery q(db);
            if (q.exec("SELECT g.app_id, g.title, i.install_dir, i.library_path, i.cover_path "
                       "FROM games g JOIN installations i ON g.app_id = i.app_id "
                       "WHERE g.hidden = 0")) {
                while (q.next()) {
                    const QString appId = q.value(0).toString();
                    const QString title = q.value(1).toString();
                    const QString installDir = q.value(2).toString();
                    const QString libraryPath = q.value(3).toString();
                    const QString coverPath = q.value(4).toString();
                    if (title.isEmpty() || installDir.isEmpty())
                        continue;
                    if (isRuntimeOrToolApp(appId, title))
                        continue;

                    QString fullPath = installDir;
                    if (!QDir::isAbsolutePath(fullPath) && !libraryPath.isEmpty())
                        fullPath = QDir::cleanPath(libraryPath + "/steamapps/common/" + installDir);
                    else
                        fullPath = QDir::cleanPath(fullPath);

                    if (!QDir(fullPath).exists())
                        continue;

                    GameEntry game;
                    const bool isAbsoluteShortcut = QDir::isAbsolutePath(installDir);
                    game.id = isAbsoluteShortcut ? makeGameId("omakade", appId) : makeGameId("steam", appId);
                    game.title = title;
                    game.source = isAbsoluteShortcut ? QStringLiteral("Omakade") : QStringLiteral("Steam");
                    game.appId = appId;
                    game.installPath = resolveGameRootFromExeDir(fullPath);
                    game.coverPath = coverPath;
                    game.protonPrefix = findProtonPrefix(steamLibs, appId);
                    game.isProton = !game.protonPrefix.isEmpty();
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            // Heroic games tracked by Omakade
            if (q.exec("SELECT app_id, name, directory, cover_path FROM heroic_games WHERE installed = 1 AND hidden = 0")) {
                while (q.next()) {
                    const QString appId = q.value(0).toString();
                    const QString name = q.value(1).toString();
                    const QString dir = QDir::cleanPath(q.value(2).toString());
                    if (name.isEmpty() || dir.isEmpty() || !QDir(dir).exists())
                        continue;
                    GameEntry game;
                    game.id = makeGameId("heroic", appId);
                    game.title = name;
                    game.source = QStringLiteral("Heroic");
                    game.installPath = dir;
                    game.coverPath = q.value(3).toString();
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            // Lutris games tracked by Omakade (with direct directory)
            if (q.exec("SELECT slug, name, directory, cover_path FROM lutris_games WHERE hidden = 0")) {
                while (q.next()) {
                    const QString slug = q.value(0).toString();
                    const QString name = q.value(1).toString();
                    const QString dir = QDir::cleanPath(q.value(2).toString());
                    if (name.isEmpty() || dir.isEmpty() || !QDir(dir).exists())
                        continue;
                    GameEntry game;
                    game.id = makeGameId("lutris", slug.isEmpty() ? name : slug);
                    game.title = name;
                    game.source = QStringLiteral("Lutris");
                    game.installPath = resolveGameRootFromExeDir(dir);
                    game.coverPath = q.value(3).toString();
                    game.customLaunchCommand = slug.isEmpty() ? QString() : QStringLiteral("lutris lutris:rungame/") + slug;
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            // Epic Games tracked by Omakade
            if (q.exec("SELECT game_id, record FROM epic_games WHERE hidden = 0")) {
                while (q.next()) {
                    const QString gameId = q.value(0).toString();
                    const QJsonObject rec = QJsonDocument::fromJson(q.value(1).toString().toUtf8()).object();
                    QString dir = QDir::cleanPath(rec.value("directory").toString());
                    if (dir.isEmpty() || !QDir(dir).exists()) {
                        const QString fallback = QDir::homePath() + "/Games/" + gameId;
                        if (QDir(fallback).exists())
                            dir = fallback;
                    }
                    if (gameId.isEmpty() || dir.isEmpty() || !QDir(dir).exists())
                        continue;
                    GameEntry game;
                    game.id = makeGameId("epic", gameId);
                    game.title = rec.value("title").toString(gameId);
                    game.source = QStringLiteral("Epic");
                    game.installPath = resolveGameRootFromExeDir(dir);
                    game.coverPath = rec.value("coverPath").toString();
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            // Nintendo Switch games (Ryujinx & Lichii) tracked by Omakade
            auto addSwitchGame = [&](const QString &sourceName, const QString &name, const QString &romPath,
                                     const QString &titleId, const QString &coverPath) {
                if (name.isEmpty())
                    return;
                QString modTarget;
                if (!titleId.isEmpty() && QDir(QDir::homePath() + "/.config/Ryujinx").exists()) {
                    modTarget = QDir::homePath() + "/.config/Ryujinx/mods/contents/" + titleId.toLower();
                    QDir().mkpath(modTarget);
                } else if (!romPath.isEmpty() && QFileInfo::exists(romPath)) {
                    modTarget = QFileInfo(romPath).absolutePath();
                } else {
                    return;
                }
                GameEntry game;
                game.id = makeGameId("switch", titleId.isEmpty() ? name : titleId);
                game.title = name;
                game.source = sourceName;
                game.installPath = modTarget;
                game.coverPath = coverPath;
                game.loaderType = QStringLiteral("SwitchMod");
                enrichMetadata(&game);
                results.append(game);
            };

            if (q.exec("SELECT name, path, title_id, cover_path FROM ryujinx_games WHERE hidden = 0")) {
                while (q.next()) {
                    addSwitchGame(QStringLiteral("Ryujinx"), q.value(0).toString(), q.value(1).toString(),
                                  q.value(2).toString(), q.value(3).toString());
                }
            }
            if (q.exec("SELECT name, path, title_id, cover_path FROM lichii_games WHERE hidden = 0")) {
                while (q.next()) {
                    addSwitchGame(QStringLiteral("Switch"), q.value(0).toString(), q.value(1).toString(),
                                  q.value(2).toString(), q.value(3).toString());
                }
            }

            // PlayStation 2 games (PCSX2) tracked by Omakade (HD texture packs & patches)
            if (q.exec("SELECT name, path, serial, cover_path FROM pcsx2_games WHERE hidden = 0")) {
                while (q.next()) {
                    const QString name = q.value(0).toString();
                    const QString romPath = q.value(1).toString();
                    const QString serial = q.value(2).toString();
                    if (name.isEmpty() || (!QFileInfo::exists(romPath) && serial.isEmpty()))
                        continue;
                    QString modTarget;
                    if (!serial.isEmpty() && QDir(QDir::homePath() + "/.config/PCSX2").exists()) {
                        modTarget = QDir::homePath() + "/.config/PCSX2/textures/" + serial;
                        QDir().mkpath(modTarget);
                    } else {
                        modTarget = QFileInfo(romPath).absolutePath();
                    }
                    GameEntry game;
                    game.id = makeGameId("pcsx2", serial.isEmpty() ? name : serial);
                    game.title = name;
                    game.source = QStringLiteral("PCSX2");
                    game.installPath = modTarget;
                    game.coverPath = q.value(3).toString();
                    game.loaderType = QStringLiteral("Emulator");
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connName);
    return results;
}

QList<GameEntry> GameDiscovery::scanHeroic(const QString &installedJsonPath) {
    QList<GameEntry> results;
    if (installedJsonPath.isEmpty())
        return results;
    QFile file(installedJsonPath);
    if (!file.open(QIODevice::ReadOnly))
        return results;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        const QJsonObject obj = it.value().toObject();
        const QString title = obj.value("title").toString();
        const QString path = QDir::cleanPath(obj.value("install_path").toString());
        if (title.isEmpty() || path.isEmpty() || !QDir(path).exists())
            continue;
        GameEntry game;
        game.id = makeGameId("heroic", it.key());
        game.title = title;
        game.source = QStringLiteral("Heroic");
        game.installPath = path;
        game.executable = obj.value("executable").toString();
        enrichMetadata(&game);
        results.append(game);
    }
    return results;
}

QList<GameEntry> GameDiscovery::scanLutris(const QString &dbPath) {
    QList<GameEntry> results;
    if (dbPath.isEmpty() || !QFileInfo::exists(dbPath))
        return results;

    const QString connName = QStringLiteral("modbox-lutris-") + QUuid::createUuid().toString(QUuid::Id128);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connName);
        db.setDatabaseName(dbPath);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        if (db.open()) {
            QSqlQuery q(db);
            if (q.exec("SELECT slug, name, directory, runner, configpath FROM games WHERE installed = 1")) {
                while (q.next()) {
                    const QString slug = q.value(0).toString();
                    const QString name = q.value(1).toString();
                    QString dir = QDir::cleanPath(q.value(2).toString());
                    const QString runner = q.value(3).toString();
                    const QString configPath = q.value(4).toString();

                    QString exePath;
                    QString winePrefix;
                    const QString yamlPath = findLutrisYaml(dbPath, configPath);
                    if (!yamlPath.isEmpty()) {
                        exePath = parseLutrisYamlField(yamlPath, "exe");
                        winePrefix = parseLutrisYamlField(yamlPath, "prefix");
                        if (dir.isEmpty() && !exePath.isEmpty())
                            dir = QFileInfo(exePath).absolutePath();
                    }

                    if (name.isEmpty() || dir.isEmpty() || !QDir(dir).exists())
                        continue;

                    GameEntry game;
                    game.id = makeGameId("lutris", slug.isEmpty() ? name : slug);
                    game.title = name;
                    game.source = QStringLiteral("Lutris");
                    game.installPath = resolveGameRootFromExeDir(dir);
                    game.executable = exePath;
                    game.protonPrefix = (!winePrefix.isEmpty() && QDir(winePrefix).exists()) ? winePrefix : QString();
                    game.isProton = runner.contains("wine", Qt::CaseInsensitive) || !game.protonPrefix.isEmpty();
                    game.customLaunchCommand = slug.isEmpty() ? QString() : QStringLiteral("lutris lutris:rungame/") + slug;
                    enrichMetadata(&game);
                    results.append(game);
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connName);
    return results;
}

QList<GameEntry> GameDiscovery::loadCustomGames(const QString &customGamesJson) {
    QList<GameEntry> results;
    QFile file(customGamesJson);
    if (!file.open(QIODevice::ReadOnly))
        return results;
    const QJsonArray arr = QJsonDocument::fromJson(file.readAll()).array();
    for (const QJsonValue &val : arr) {
        GameEntry g = GameEntry::fromJson(val.toObject());
        if (!g.id.isEmpty() && !g.installPath.isEmpty()) {
            g.isCustom = true;
            enrichMetadata(&g);
            results.append(g);
        }
    }
    return results;
}

bool GameDiscovery::saveCustomGames(const QString &customGamesJson, const QList<GameEntry> &games) {
    QDir().mkpath(QFileInfo(customGamesJson).absolutePath());
    QJsonArray arr;
    for (const GameEntry &g : games)
        arr.append(g.toJson());
    QSaveFile file(customGamesJson);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    return file.commit();
}

QList<GameEntry> GameDiscovery::discoverAll(const DiscoveryPaths &paths) {
    QList<GameEntry> combined;
    QHash<QString, int> byCanonicalPath;
    QHash<QString, int> byId;

    auto mergeList = [&](const QList<GameEntry> &list) {
        for (const GameEntry &g : list) {
            const QString canon = QFileInfo(g.installPath).canonicalFilePath();
            const QString keyPath = canon.isEmpty() ? QDir::cleanPath(g.installPath) : canon;
            if (byId.contains(g.id)) {
                GameEntry &existing = combined[byId.value(g.id)];
                if (existing.coverPath.isEmpty() && !g.coverPath.isEmpty())
                    existing.coverPath = g.coverPath;
                if (existing.heroCoverPath.isEmpty() && !g.heroCoverPath.isEmpty())
                    existing.heroCoverPath = g.heroCoverPath;
                if (existing.protonPrefix.isEmpty() && !g.protonPrefix.isEmpty()) {
                    existing.protonPrefix = g.protonPrefix;
                    existing.isProton = true;
                }
                continue;
            }
            if (byCanonicalPath.contains(keyPath)) {
                GameEntry &existing = combined[byCanonicalPath.value(keyPath)];
                if (existing.coverPath.isEmpty() && !g.coverPath.isEmpty())
                    existing.coverPath = g.coverPath;
                if (existing.heroCoverPath.isEmpty() && !g.heroCoverPath.isEmpty())
                    existing.heroCoverPath = g.heroCoverPath;
                if (existing.protonPrefix.isEmpty() && !g.protonPrefix.isEmpty()) {
                    existing.protonPrefix = g.protonPrefix;
                    existing.isProton = true;
                }
                continue;
            }
            byId.insert(g.id, combined.size());
            byCanonicalPath.insert(keyPath, combined.size());
            combined.append(g);
        }
    };

    // Custom games come first so user-configured slugs/loaders take precedence.
    mergeList(loadCustomGames(paths.customGamesJson));
    mergeList(scanSteam(paths.steamRoot));
    mergeList(scanOmakade(paths.omakadeDb, paths.steamRoot));
    mergeList(scanHeroic(paths.heroicInstalledJson));
    mergeList(scanLutris(paths.lutrisDb));

    std::sort(combined.begin(), combined.end(), [](const GameEntry &a, const GameEntry &b) {
        return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
    });
    return combined;
}
