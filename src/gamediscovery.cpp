#include "gamediscovery.h"

#include "deployer.h"
#include "pathsafety.h"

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
        {"489830", {"", "skyrimspecialedition", "CreationEngine", false, false}},
        {"72850", {"", "skyrim", "CreationEngine", false, false}},
        {"377160", {"", "fallout4", "CreationEngine", false, false}},
        {"22300", {"", "fallout3", "CreationEngine", false, false}},
        {"22370", {"", "fallout3", "CreationEngine", false, false}},
        {"22380", {"", "newvegas", "CreationEngine", false, false}},
        {"22330", {"", "oblivion", "CreationEngine", false, false}},
        {"1716740", {"", "starfield", "CreationEngine", false, false}},
        {"3146520", {"webfishing", "webfishing", "GDWeave", false, false}},
        {"1086940", {"", "baldursgate3", "BG3", false, false}},
        {"413150", {"", "stardewvalley", "SMAPI", false, false}},
        // FromSoftware games, whose mods start through me3
        {"1245620", {"", "eldenring", "ME3", false, false}},
        {"2622380", {"", "eldenringnightreign", "ME3", false, false}},
        {"814380", {"", "sekiro", "ME3", false, false}},
        {"374320", {"", "darksouls3", "ME3", false, false}},
        {"1888160", {"", "armoredcore6firesofrubicon", "ME3", false, false}},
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
        {"skyrimspecialedition", {"", "skyrimspecialedition", "CreationEngine", false, false}},
        {"theelderscrollsvskyrimspecialedition", {"", "skyrimspecialedition", "CreationEngine", false, false}},
        {"fallout4", {"", "fallout4", "CreationEngine", false, false}},
        {"fallout3", {"", "fallout3", "CreationEngine", false, false}},
        {"fallout3gameoftheyearedition", {"", "fallout3", "CreationEngine", false, false}},
        {"falloutnewvegas", {"", "newvegas", "CreationEngine", false, false}},
        {"oblivion", {"", "oblivion", "CreationEngine", false, false}},
        {"starfield", {"", "starfield", "CreationEngine", false, false}},
        {"webfishing", {"webfishing", "webfishing", "GDWeave", false, false}},
        {"stardewvalley", {"", "stardewvalley", "SMAPI", false, false}},
        {"baldursgate3", {"", "baldursgate3", "BG3", false, false}},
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

struct CommunityTable {
    struct Community {
        QString loader;
        QStringList steamIds;
        QHash<QString, QString> routes;
    };
    QHash<QString, Community> bySlug;
    QHash<QString, QString> slugBySteamId;
    QHash<QString, QString> slugByTitle;
    QHash<QString, QString> loaderByPackage;
};

const CommunityTable &communityTable() {
    static const CommunityTable table = [] {
        CommunityTable t;
        QFile f(QStringLiteral(":/data/thunderstore.json"));
        if (!f.open(QIODevice::ReadOnly))
            return t;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject games = root.value("games").toObject();
        for (auto it = games.begin(); it != games.end(); ++it) {
            const QJsonObject game = it.value().toObject();
            CommunityTable::Community c;
            c.loader = game.value("loader").toString();
            for (const QJsonValue &id : game.value("steam").toArray()) {
                c.steamIds << id.toString();
                t.slugBySteamId.insert(id.toString(), it.key());
            }
            const QJsonObject routes = game.value("routes").toObject();
            for (auto route = routes.begin(); route != routes.end(); ++route)
                c.routes.insert(route.key(), route.value().toString());
            for (const QJsonValue &title : game.value("titles").toArray())
                t.slugByTitle.insert(normalizeTitleKey(title.toString()), it.key());
            t.bySlug.insert(it.key(), c);
        }
        const QJsonObject packages = root.value("packages").toObject();
        for (auto it = packages.begin(); it != packages.end(); ++it)
            t.loaderByPackage.insert(it.key().toLower(), it.value().toString());
        return t;
    }();
    return table;
}

// The Steam ID decides when there is one: two games can share a title.
QString matchCommunity(const QString &steamId, const QString &title) {
    const CommunityTable &table = communityTable();
    if (!steamId.isEmpty() && table.slugBySteamId.contains(steamId))
        return table.slugBySteamId.value(steamId);
    const QString key = normalizeTitleKey(title);
    const QString slug = table.slugByTitle.value(key);
    if (!slug.isEmpty())
        return steamId.isEmpty() || table.bySlug.value(slug).steamIds.isEmpty() ? slug : QString();
    // Communities newer than the bundled list.
    return cachedThunderstoreCommunities().value(key);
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
    // Where the distribution's own package and Flatpak keep things. A Snap can't be let into Modbox's folder.
    const auto firstThere = [&](const QStringList &places) {
        for (const QString &place : places) {
            if (QFileInfo::exists(home + place))
                return home + place;
        }
        return home + places.first();
    };
    paths.steamRoot = firstThere({"/.local/share/Steam", "/.steam/steam", "/.steam/debian-installation",
                                  "/.var/app/com.valvesoftware.Steam/.local/share/Steam"});
    if (const QString real = QFileInfo(paths.steamRoot).canonicalFilePath(); !real.isEmpty() && !paths.steamRoot.endsWith("/.local/share/Steam"))
        paths.steamRoot = real;

    paths.omakadeDb = home + "/.local/share/omakade/library.sqlite3";
    paths.heroicInstalledJson = firstThere({"/.config/heroic/legendaryConfig/legendary/installed.json",
                                            "/.var/app/com.heroicgameslauncher.hgl/config/heroic/legendaryConfig/legendary/installed.json"});
    paths.epicInstallations = home + "/.local/share/com.epicgames.eglv2/installations.jsonl";
    paths.lutrisDb = firstThere({"/.local/share/lutris/pga.db", "/.var/app/net.lutris.Lutris/data/lutris/pga.db"});
    paths.customGamesJson = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/custom-games.json";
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
    // Both: MelonLoader/ alone is what it leaves behind once it is removed. Its newer versions also load
    // through winhttp.dll, which BepInEx uses as well.
    if (topEntries.contains("MelonLoader", Qt::CaseInsensitive)
        && (topEntries.contains("version.dll", Qt::CaseInsensitive)
            || (topEntries.contains("winhttp.dll", Qt::CaseInsensitive) && !topEntries.contains("doorstop_config.ini", Qt::CaseInsensitive))))
        return QStringLiteral("MelonLoader");
    if (topEntries.contains("GDWeave", Qt::CaseInsensitive) && topEntries.contains("winmm.dll", Qt::CaseInsensitive))
        return QStringLiteral("GDWeave");
    if (topEntries.contains("StardewModdingAPI.dll", Qt::CaseInsensitive)
        || topEntries.contains("Stardew Valley.dll", Qt::CaseInsensitive)
        || (topEntries.contains("StardewValley", Qt::CaseInsensitive) && dir.exists("Content")))
        return QStringLiteral("SMAPI");
    if (dir.exists("Data/Gustav.pak") || dir.exists("bin/bg3") || dir.exists("bin/bg3.exe") || dir.exists("bin/bg3_dx11.exe"))
        return QStringLiteral("BG3");
    // Bethesda Creation Engine titles ship master .esm files inside Data/.
    if (dir.exists("Data") && !QDir(dir.filePath("Data")).entryList({"*.esm"}, QDir::Files).isEmpty())
        return QStringLiteral("CreationEngine");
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
    // bin/bg3.exe and bin/x64/witcher3.exe: the game is the folder around bin, whatever tools lie next to it.
    auto hasBin = [&](const QString &path) {
        for (const QString &bin : QDir(path).entryList({"bin", "binaries"}, QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString at = path + "/" + bin;
            const QStringList subs = QDir(at).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            if (hasExe(at) || std::any_of(subs.cbegin(), subs.cend(), [&](const QString &sub) { return hasExe(at + "/" + sub); }))
                return true;
        }
        return false;
    };
    // Unreal and Unity folders are recognisable even when the exe sits deeper.
    auto looksLikeGame = [&](const QString &path) {
        const QDir dir(path);
        if (hasExe(path) || hasBin(path) || dir.exists("Engine") || !dir.entryList({"*_Data"}, QDir::Dirs).isEmpty())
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
                || lower == "bin" || lower == "binaries" || lower == "launcher" || lower == "tools")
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
            build.executable = name;
            const QByteArray head = exe.read(4096);
            if (head.startsWith("\x7f" "ELF") && !root.exists(".forceproton")) {
                // Native Linux builds can still be named .exe, so trust the header unless .forceproton forces Proton.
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

// Names what a game's mods need when Modbox can't set it up, so it never claims they'll work.
static QString missingLoaderFor(const QString &communityLoader, const QString &nexusDomain) {
    static const QHash<QString, QString> byCommunity = {
        {"godotml", "Godot Mod Loader"}, {"umm", "Unity Mod Manager"},
        {"mio", "MIO"}, {"northstar", "Northstar"}, {"bepisloader", "BepisLoader"}, {"rivet", "Rivet"},
    };
    if (byCommunity.contains(communityLoader))
        return byCommunity.value(communityLoader);
    if (!communityLoader.isEmpty())
        return {};
    static const QHash<QString, QString> byNexus = {
        {"slaythespire", "ModTheSpire"},
    };
    return byNexus.value(nexusDomain);
}

QString GameDiscovery::flatpakOf(const QString &path) {
    static const QRegularExpression folder(QStringLiteral("/\\.var/app/([A-Za-z0-9_.-]+)/"));
    return folder.match(path).captured(1);
}

bool GameDiscovery::flatpakMaySee(const QString &app, const QString &folder, const QString &home) {
    if (app.isEmpty() || app == "net.lutris.Lutris")
        return true; // Comes with access to the home folder
    for (const QString &overrides : {home + "/.local/share/flatpak/overrides/", QStringLiteral("/var/lib/flatpak/overrides/")}) {
        for (const QString &name : {app, QStringLiteral("global")}) {
            QFile file(overrides + name);
            if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
                continue;
            for (QString line : QString::fromUtf8(file.readAll()).split('\n')) {
                if (!line.startsWith("filesystems="))
                    continue;
                for (QString place : line.mid(12).split(';', Qt::SkipEmptyParts)) {
                    // Mods save their settings in that folder, so reading alone isn't enough.
                    if (place.startsWith('!') || place.endsWith(":ro"))
                        continue;
                    place = place.section(':', 0, 0);
                    if (place == "host" || place == "home")
                        return true;
                    if (place.startsWith("xdg-data"))
                        place.replace(0, 8, home + "/.local/share");
                    else if (place.startsWith('~'))
                        place.replace(0, 1, home);
                    place = QDir::cleanPath(place);
                    if (place.startsWith('/') && (folder == place || folder.startsWith(place + "/")))
                        return true;
                }
            }
        }
    }
    return false;
}

QString GameDiscovery::missingLoaderFor(const GameEntry &game) {
    return ::missingLoaderFor(communityLoader(game.thunderstoreSlug), game.nexusDomain);
}

static QString bethesdaMaster(const QString &path) {
    static const QList<QPair<QString, QString>> masters = {
        {"falloutnv.esm", "falloutnewvegas"}, {"fallout3.esm", "fallout3"}, {"fallout4.esm", "fallout4"},
        {"starfield.esm", "starfield"}, {"oblivion.esm", "oblivion"}, {"skyrim.esm", "skyrimspecialedition"},
    };
    const QDir data(path + "/" + Deployer::resolveCaseInsensitivePath(path, "Data"));
    QSet<QString> there;
    for (const QString &name : data.entryList({"*.esm"}, QDir::Files))
        there.insert(name.toLower());
    for (const auto &[file, title] : masters) {
        if (there.contains(file) && (file != "skyrim.esm" || QFileInfo::exists(path + "/SkyrimSE.exe")))
            return title;
    }
    return {};
}

void GameDiscovery::enrichMetadata(GameEntry *game, bool keepFolder) {
    if (!game)
        return;

    if (!keepFolder && game->loaderType != "SwitchMod" && game->loaderType != "Emulator" && game->loaderType != "Recomp")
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
        } else if (const QString master = bethesdaMaster(game->installPath); !master.isEmpty()) {
            // Every shop has its own name for these, such as "Ultimate Edition". Their files are the same.
            info = byTitle.value(master);
            matched = true;
        }
    }

    if (matched) {
        if (game->thunderstoreSlug.isEmpty())
            game->thunderstoreSlug = info.thunderstoreSlug;
        if (game->nexusDomain.isEmpty())
            game->nexusDomain = info.nexusDomain;
    }
    const QString community = matched && info.antiCheatOrOnline ? QString() : matchCommunity(game->appId, game->title);
    if (game->thunderstoreSlug.isEmpty())
        game->thunderstoreSlug = community;

    if (game->loaderType.isEmpty() || game->loaderType == "Generic") {
        const QString detected = loaderTypeFor(detectLoaderType(game->installPath, game->title), game->thunderstoreSlug);
        if (detected != "Generic")
            game->loaderType = detected;
        else if (matched && !info.defaultLoader.isEmpty())
            game->loaderType = info.defaultLoader;
        else if (communityLoader(game->thunderstoreSlug) == "bepinex")
            game->loaderType = QStringLiteral("BepInEx");
        else if (communityLoader(game->thunderstoreSlug) == "gdweave")
            game->loaderType = QStringLiteral("GDWeave");
        else if (communityLoader(game->thunderstoreSlug) == "return-of-modding")
            game->loaderType = QStringLiteral("ReturnOfModding");
        else
            game->loaderType = QStringLiteral("Generic");
    }

    game->missingLoader = missingLoaderFor(*game);

    const bool knownHub = !community.isEmpty()
                          || (matched && (!info.nexusDomain.isEmpty() || !info.thunderstoreSlug.isEmpty() || info.hasSteamWorkshop));
    game->hasAntiCheat = hasAntiCheatFiles(game->installPath);
    game->modsBlocked = (matched && info.antiCheatOrOnline) || (game->hasAntiCheat && !knownHub);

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
    game->hasSteamWorkshop = hasWorkshop;

    if (game->modsBlocked) {
        game->modsAvailable = false;
        game->modHubLabel = tr("Online / Anti-cheat");
    } else if (!game->missingLoader.isEmpty() && !hasWorkshop) {
        game->modsAvailable = false;
        game->modHubLabel = tr("Not supported yet");
    } else if (hasTs && hasNexus) {
        game->modsAvailable = true;
        game->modHubLabel = tr("1-click mods + Nexus");
    } else if (hasTs) {
        game->modsAvailable = true;
        game->modHubLabel = tr("1-click mods");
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
        game->modHubLabel = tr("Recomp mods");
    } else if (game->loaderType == "SwitchMod" || game->loaderType == "Emulator") {
        game->modsAvailable = false;
        game->modHubLabel = tr("Console / Emulator");
    } else {
        game->modsAvailable = false;
        game->modHubLabel = tr("No mod hub yet");
    }

    if (game->activeProfile.isEmpty())
        game->activeProfile = QStringLiteral("Default");
}

static QString findSteamCoverImage(const QString &steamRoot, const QString &appId, bool wantHero) {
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
            game.isProton = !game.protonPrefix.isEmpty() || QFileInfo::exists(fullInstallPath + "/.forceproton");
            game.flatpak = flatpakOf(steamRoot);
            game.coverPath = findSteamCoverImage(steamRoot, appId, false);
            game.heroCoverPath = findSteamCoverImage(steamRoot, appId, true);
            enrichMetadata(&game);
            results.append(game);
        }
    }
    results.append(scanSteamShortcutsVdf(steamRoot, libraries));
    return results;
}

QString GameDiscovery::lutrisLaunchCommand(const QString &flatpakId, const QString &slug) {
    // The same kind of token Epic's own launcher id has to be. A slug from the local database
    // is not a command the user typed.
    static const QRegularExpression token(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    if (!token.match(slug).hasMatch() || (!flatpakId.isEmpty() && !token.match(flatpakId).hasMatch()))
        return {};
    if (flatpakId.isEmpty())
        return QStringLiteral("lutris lutris:rungame/%1").arg(slug);
    return QStringLiteral("flatpak run %1 lutris:rungame/%2").arg(flatpakId, slug);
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
                    game.customLaunchCommand = lutrisLaunchCommand(game.flatpak, slug);
                    enrichMetadata(&game);
                    results.append(game);
                }
            }

            // Epic Games tracked by Omakade
            if (q.exec("SELECT game_id, record FROM epic_games WHERE hidden = 0")) {
                while (q.next()) {
                    const QString gameId = q.value(0).toString();
                    const QJsonObject rec = QJsonDocument::fromJson(q.value(1).toString().toUtf8()).object();
                    const QString place = rec.value("directory").toString();
                    QString dir = QDir::cleanPath(place.isEmpty() ? rec.value("path").toString() : place);
                    if (dir.isEmpty() || !QDir(dir).exists()) {
                        const QString fallback = childFile(QDir::homePath() + "/Games", gameId);
                        if (!fallback.isEmpty() && QDir(fallback).exists())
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
                const QString ryujinx = QDir::homePath() + "/.config/Ryujinx";
                const QString contents = childFile(ryujinx + "/mods/contents", titleId.toLower());
                if (!titleId.isEmpty() && !contents.isEmpty() && QDir(ryujinx).exists()) {
                    modTarget = contents;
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

// Epic keeps Fallout 3 and New Vegas in a folder for each language, next to nothing else.
static QString languageFolder(const QString &path, const QString &executable) {
    const QString inside = QDir::cleanPath(executable).replace('\\', '/').section('/', 0, 0);
    const bool isOne = executable.contains('/') && !inside.startsWith('.') && !QDir(path + "/Data").exists() && QDir(path + "/" + inside + "/Data").exists();
    return isOne ? path + "/" + inside : path;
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
        game.flatpak = flatpakOf(installedJsonPath);
        game.executable = obj.value("executable").toString();
        game.installPath = languageFolder(path, game.executable);
        // Heroic keeps one settings file per game, next to the folder with its library.
        const QString heroic = QDir::cleanPath(QFileInfo(installedJsonPath).absolutePath() + "/../..");
        const QString configPath = childFile(heroic + "/GamesConfig", it.key() + ".json");
        QFile config(configPath);
        if (!configPath.isEmpty() && config.open(QIODevice::ReadOnly)) {
            const QJsonObject settings = QJsonDocument::fromJson(config.readAll()).object().value(it.key()).toObject();
            const QString prefix = settings.value("winePrefix").toString();
            if (!prefix.isEmpty()) {
                // Proton keeps the prefix in pfx/, plain Wine uses the folder itself.
                const bool proton = settings.value("wineVersion").toObject().value("type").toString() == "proton";
                const bool nested = QFileInfo::exists(prefix + "/pfx/user.reg") || (proton && !QFileInfo::exists(prefix + "/user.reg"));
                game.protonPrefix = QDir::cleanPath(nested ? prefix + "/pfx" : prefix);
                game.isProton = true;
            }
        }
        enrichMetadata(&game);
        results.append(game);
    }
    return results;
}

// One line for everything that happened to an installation, the newest last.
QList<GameEntry> GameDiscovery::scanEpic(const QString &installationsPath) {
    QList<GameEntry> results;
    QFile file(installationsPath);
    if (installationsPath.isEmpty() || !file.open(QIODevice::ReadOnly))
        return results;
    QStringList order;
    QHash<QString, QJsonObject> newest;
    while (!file.atEnd()) {
        const QJsonObject line = QJsonDocument::fromJson(file.readLine()).object();
        const QString id = line.value("installationId").toString();
        if (id.isEmpty())
            continue;
        if (!newest.contains(id))
            order << id;
        newest.insert(id, line);
    }
    const QString root = QFileInfo(installationsPath).absolutePath();
    QFile catalog(root + "/cache/prod/catalog-cache.json"); // Only a cache, so it may know nothing
    const QJsonObject items = catalog.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(catalog.readAll()).object().value("items").toObject() : QJsonObject();

    static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_-]+$"));
    for (const QString &id : std::as_const(order)) {
        const QJsonObject line = newest.value(id);
        const QString app = line.value("artifactId").toString(), item = line.value("itemId").toString(), space = line.value("namespace").toString();
        const QString dir = QDir::cleanPath(line.value("dir").toString());
        // An add-on is part of its game. Without a version, the first download isn't done yet.
        if (line.contains("parentInstallationId") || line.value("version").toString().isEmpty() || !plain.match(app).hasMatch()
            || !QDir::isAbsolutePath(dir) || !QDir(dir).exists())
            continue;
        GameEntry game;
        game.id = makeGameId("epic", app);
        game.title = items.value(item).toObject().value("item").toObject().value("title").toString().simplified();
        if (game.title.isEmpty())
            game.title = QFileInfo(dir).fileName();
        game.source = QStringLiteral("Epic");
        game.executable = line.value("launchExecutable").toString();
        game.installPath = languageFolder(dir, game.executable);
        if (line.value("platform").toString() == "Windows") {
            const QString prefix = root + "/compat/compatdata/" + app + "/pfx";
            game.isProton = true;
            game.protonPrefix = QDir(prefix).exists() ? prefix : QString();
        }
        if (plain.match(item).hasMatch() && plain.match(space).hasMatch())
            game.customLaunchCommand = "xdg-open 'com.epicgames.launcher://apps/" + space + "%3A" + item + "%3A" + app + "?action=launch&silent=true'";
        enrichMetadata(&game);
        results.append(game);
    }
    return results;
}

QString GameDiscovery::communityLoader(const QString &slug) {
    return communityTable().bySlug.value(slug.toLower()).loader;
}

QString GameDiscovery::loaderTypeFor(const QString &detected, const QString &slug) {
    const QString loader = communityLoader(slug);
    const bool open = detected.isEmpty() || detected == "Generic" || detected == "BepInEx";
    if (open && loader.endsWith("melonloader"))
        return QStringLiteral("MelonLoader");
    if (open && loader == "gdweave")
        return QStringLiteral("GDWeave");
    if (open && loader == "return-of-modding")
        return QStringLiteral("ReturnOfModding");
    // Its mods on Thunderstore need UE4SS, before UE4SS is there to be found.
    if ((open || detected == "UnrealPak") && loader == "shimloader")
        return QStringLiteral("UE4SS");
    return detected;
}

QHash<QString, QString> GameDiscovery::communityRoutes(const QString &slug) {
    return communityTable().bySlug.value(slug.toLower()).routes;
}

QString GameDiscovery::packageLoader(const QString &fullName) {
    return communityTable().loaderByPackage.value(fullName.toLower());
}

bool GameDiscovery::hasAntiCheatFiles(const QString &gameRoot) {
    static const QStringList marks = {
        "easyanticheat", "battleye", "beservice", "start_protected_game", "eaanticheat",
        "anticheatexpert", "gameguard", "xigncode", "equ8",
    };
    auto marked = [](const QString &path) {
        const QStringList entries = QDir(path).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        return std::any_of(entries.cbegin(), entries.cend(), [](const QString &entry) {
            return std::any_of(marks.cbegin(), marks.cend(), [&](const QString &mark) {
                return entry.startsWith(mark, Qt::CaseInsensitive);
            });
        });
    };
    if (marked(gameRoot))
        return true;
    // It sits next to the exe, which is often one folder down or in Unreal's Binaries/Win64.
    const QStringList subs = QDir(gameRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    return std::any_of(subs.cbegin(), subs.cend(), [&](const QString &sub) {
        const QString path = gameRoot + "/" + sub;
        return marked(path) || marked(path + "/Binaries/Win64");
    });
}

QString GameDiscovery::lutrisDefaultPrefix(const QString &exePath, const QString &wineVersion, const QString &home) {
    auto isPrefix = [](const QString &path) {
        return QDir(path + "/drive_c").exists() && QFileInfo::exists(path + "/user.reg");
    };
    if (!exePath.isEmpty()) {
        QDir dir = QFileInfo(exePath).absoluteDir();
        do {
            for (const QString &candidate : {dir.absolutePath(), dir.filePath("prefix"), dir.filePath("pfx")}) {
                if (isPrefix(candidate))
                    return QDir::cleanPath(candidate);
            }
        } while (!dir.isRoot() && dir.cdUp());
    }
    // Lutris runs its own default and every Proton through umu. Its old "lutris-GE-Proton8-26"
    // builds are plain Wine despite the name.
    const QString version = wineVersion.toLower();
    const bool proton = version.isEmpty() || (version.contains("proton") && !version.startsWith("lutris-"));
    const QString shared = home + (proton ? "/Games/umu/umu-default" : "/.wine");
    return isPrefix(shared) ? shared : QString();
}

QList<GameEntry> GameDiscovery::scanLutris(const QString &dbPath, const QString &home) {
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

                    const bool usesWine = runner.contains("wine", Qt::CaseInsensitive);
                    QString exePath;
                    QString winePrefix;
                    const QString yamlPath = findLutrisYaml(dbPath, configPath);
                    if (!yamlPath.isEmpty()) {
                        auto path = [&](const char *field) {
                            const QString value = parseLutrisYamlField(yamlPath, field);
                            return value.startsWith("~/") ? home + value.mid(1) : value;
                        };
                        exePath = path("exe");
                        winePrefix = path("prefix");
                        if (dir.isEmpty() && !exePath.isEmpty())
                            dir = QFileInfo(exePath).absolutePath();
                    }
                    if (usesWine && winePrefix.isEmpty()) {
                        QString version = parseLutrisYamlField(yamlPath, "version");
                        for (const QString &runnerYaml : {home + "/.local/share/lutris/runners/wine.yml",
                                                          home + "/.config/lutris/runners/wine.yml"}) {
                            if (version.isEmpty())
                                version = parseLutrisYamlField(runnerYaml, "version");
                        }
                        const QString exe = exePath.isEmpty() || QDir::isAbsolutePath(exePath) ? exePath : dir + "/" + exePath;
                        winePrefix = lutrisDefaultPrefix(exe, version, home);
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
                    game.isProton = usesWine || !game.protonPrefix.isEmpty();
                    game.flatpak = flatpakOf(dbPath);
                    game.customLaunchCommand = lutrisLaunchCommand(game.flatpak, slug);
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

bool GameDiscovery::canReadCustomGames(const QString &customGamesJson, QString *error) {
    QFile file(customGamesJson);
    if (!file.exists() || (file.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(file.readAll()).isArray()))
        return true;
    *error = tr("The list of games you added is damaged, so Modbox changes nothing: %1. Put that file back from a backup, or delete it to start over.").arg(customGamesJson);
    return false;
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
                if (existing.heroCoverPath.isEmpty())
                    existing.heroCoverPath = g.heroCoverPath;
                if (existing.source == "Epic" && existing.customLaunchCommand.isEmpty())
                    existing.customLaunchCommand = g.customLaunchCommand;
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
                if (existing.heroCoverPath.isEmpty())
                    existing.heroCoverPath = g.heroCoverPath;
                if (existing.source == "Epic" && existing.customLaunchCommand.isEmpty())
                    existing.customLaunchCommand = g.customLaunchCommand;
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
    mergeList(scanEpic(paths.epicInstallations));
    mergeList(scanLutris(paths.lutrisDb));

    std::sort(combined.begin(), combined.end(), [](const GameEntry &a, const GameEntry &b) {
        return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
    });
    return combined;
}
