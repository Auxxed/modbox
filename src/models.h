#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

struct GameEntry {
    QString id;                   // Stable slug/key, e.g. "steam-1623730" or "custom-gta-sa"
    QString title;                // Human title
    QString source;               // "Steam", "Omakade", "Heroic", "Lutris", "Recomp", "Custom"
    QString appId;                // Steam AppID if applicable
    QString installPath;          // Absolute game root directory
    QString protonPrefix;         // Absolute compatdata/<appid>/pfx if Proton
    QString executable;           // Relative or absolute executable hint
    QString coverPath;            // Optional cover image from Omakade/Steam
    QString heroCoverPath;        // Optional wide picture from Steam's library cache
    QString loaderType;           // "BepInEx", "UE4SS", "UnrealPak", "REDengine", "ASI/DLL", "Recomp", "Generic"
    QString thunderstoreSlug;     // Thunderstore community slug, e.g. "palworld", "lethal-company"
    QString nexusDomain;          // Nexus game domain, e.g. "palworld", "liesofp"
    QString activeProfile;        // Currently selected profile name
    QString deployedProfile;      // Currently deployed profile name ("" if undeployed/vanilla)
    QString customLaunchCommand;  // Optional custom launch command for non-Steam/recomp games
    QString modHubLabel;          // Friendly label: "Thunderstore", "Nexus Mods", "Steam Workshop", "Online / Anti-cheat", etc.
    bool modsAvailable = false;   // True when game has a known mod hub, active mods, or custom mod setup
    bool hasAntiCheat = false;    // Anti-cheat files were found in the game folder
    bool modsBlocked = false;     // Online game: never install a mod loader, whatever it is linked to
    bool hasSteamWorkshop = false;
    QString flatpak;              // Launcher that keeps the game in its own sandbox: "com.valvesoftware.Steam"
    QString missingLoader;        // What this game's mods need and Modbox can't set up: "SMAPI", "load order"
    bool isProton = false;
    bool isCustom = false;
    int enabledModCount = 0;
    int totalModCount = 0;
    int conflictCount = 0;

    QJsonObject toJson() const {
        return {
            {"id", id},
            {"title", title},
            {"source", source},
            {"appId", appId},
            {"installPath", installPath},
            {"protonPrefix", protonPrefix},
            {"executable", executable},
            {"coverPath", coverPath},
            {"heroCoverPath", heroCoverPath},
            {"loaderType", loaderType},
            {"thunderstoreSlug", thunderstoreSlug},
            {"nexusDomain", nexusDomain},
            {"activeProfile", activeProfile},
            {"deployedProfile", deployedProfile},
            {"customLaunchCommand", customLaunchCommand},
            {"modHubLabel", modHubLabel},
            {"modsAvailable", modsAvailable},
            {"hasAntiCheat", hasAntiCheat},
            {"modsBlocked", modsBlocked},
            {"hasSteamWorkshop", hasSteamWorkshop},
            {"missingLoader", missingLoader},
            {"isProton", isProton},
            {"isCustom", isCustom},
            {"enabledModCount", enabledModCount},
            {"totalModCount", totalModCount},
            {"conflictCount", conflictCount},
        };
    }

    QVariantMap toVariantMap() const { return toJson().toVariantMap(); }

    static GameEntry fromJson(const QJsonObject &obj) {
        GameEntry g;
        g.id = obj.value("id").toString();
        g.title = obj.value("title").toString();
        g.source = obj.value("source").toString();
        g.appId = obj.value("appId").toString();
        g.installPath = obj.value("installPath").toString();
        g.protonPrefix = obj.value("protonPrefix").toString();
        g.executable = obj.value("executable").toString();
        g.coverPath = obj.value("coverPath").toString();
        g.heroCoverPath = obj.value("heroCoverPath").toString();
        g.loaderType = obj.value("loaderType").toString("Generic");
        g.thunderstoreSlug = obj.value("thunderstoreSlug").toString();
        g.nexusDomain = obj.value("nexusDomain").toString();
        g.activeProfile = obj.value("activeProfile").toString("Default");
        g.deployedProfile = obj.value("deployedProfile").toString();
        g.customLaunchCommand = obj.value("customLaunchCommand").toString();
        g.modHubLabel = obj.value("modHubLabel").toString();
        g.modsAvailable = obj.value("modsAvailable").toBool(false);
        g.isProton = obj.value("isProton").toBool(false);
        g.isCustom = obj.value("isCustom").toBool(false);
        g.enabledModCount = obj.value("enabledModCount").toInt(0);
        g.totalModCount = obj.value("totalModCount").toInt(0);
        g.conflictCount = obj.value("conflictCount").toInt(0);
        return g;
    }
};

struct ModEntry {
    QString id;              // Unique mod key within game, e.g. "Author-ModName" or "local-foo"
    QString name;            // Display name
    QString author;          // Author / namespace
    QString version;         // Semantic version string
    QString source;          // "thunderstore", "nexus", "local", "url"
    QString sourceRef;       // Full Thunderstore dependency string, Nexus ID, or URL
    QString description;     // Short summary
    QString installKind;     // "bepinex", "unreal_pak", "ue4ss", "asi_dll", "recomp", "root"
    QString stagingPath;     // Absolute path to staged files
    QString sha256;          // Archive/content hash for reproducible bundles
    QStringList dependencies;
    QStringList provides;    // Other names that mods can need it by, such as the ids of SMAPI
    QStringList files;       // Relative deployed target paths
    QStringList conflicts;   // Target paths colliding with other enabled mods
    bool enabled = true;
    int priority = 0;        // Higher priority wins conflicts

    QJsonObject toJson() const {
        QJsonArray deps, prov, fls, conf;
        for (const QString &d : dependencies) deps.append(d);
        for (const QString &p : provides) prov.append(p);
        for (const QString &f : files) fls.append(f);
        for (const QString &c : conflicts) conf.append(c);
        return {
            {"id", id},
            {"name", name},
            {"author", author},
            {"version", version},
            {"source", source},
            {"sourceRef", sourceRef},
            {"description", description},
            {"installKind", installKind},
            {"stagingPath", stagingPath},
            {"sha256", sha256},
            {"dependencies", deps},
            {"provides", prov},
            {"files", fls},
            {"conflicts", conf},
            {"enabled", enabled},
            {"priority", priority},
        };
    }

    QVariantMap toVariantMap() const { return toJson().toVariantMap(); }

    bool needs(const ModEntry &other) const {
        for (const QString &dep : dependencies) {
            // Thunderstore's read "Owner-Name-1.2.3".
            if (dep.compare(other.id, Qt::CaseInsensitive) == 0 || dep.section('-', 0, -2).compare(other.id, Qt::CaseInsensitive) == 0
                || other.provides.contains(dep, Qt::CaseInsensitive))
                return other.id != id;
        }
        return false;
    }

    static ModEntry fromJson(const QJsonObject &obj) {
        ModEntry m;
        m.id = obj.value("id").toString();
        m.name = obj.value("name").toString();
        m.author = obj.value("author").toString();
        m.version = obj.value("version").toString("1.0.0");
        m.source = obj.value("source").toString("local");
        m.sourceRef = obj.value("sourceRef").toString();
        m.description = obj.value("description").toString();
        m.installKind = obj.value("installKind").toString("root");
        m.stagingPath = obj.value("stagingPath").toString();
        m.sha256 = obj.value("sha256").toString();
        for (const QJsonValue &v : obj.value("dependencies").toArray()) m.dependencies << v.toString();
        for (const QJsonValue &v : obj.value("provides").toArray()) m.provides << v.toString();
        for (const QJsonValue &v : obj.value("files").toArray()) m.files << v.toString();
        for (const QJsonValue &v : obj.value("conflicts").toArray()) m.conflicts << v.toString();
        m.enabled = obj.value("enabled").toBool(true);
        m.priority = obj.value("priority").toInt(0);
        return m;
    }
};

// A file of a Nexus collection that still has to come.
struct WantedFile {
    QString domain, modId, fileId; // On Nexus Mods
    QString name, version;
    QString url; // Where to get it, if that is somewhere else

    QString key() const { return "nexus-" + domain + "-" + modId + "-" + fileId; } // The id of the mod, once it is here
    QJsonObject toJson() const {
        return {{"domain", domain}, {"modId", modId}, {"fileId", fileId}, {"name", name}, {"version", version}, {"url", url}};
    }
    static WantedFile fromJson(const QJsonObject &o) {
        return {o.value("domain").toString(), o.value("modId").toString(), o.value("fileId").toString(),
                o.value("name").toString(), o.value("version").toString(), o.value("url").toString()};
    }
};

struct ProfileEntry {
    QString name;            // "Vanilla", "Default", "Co-op Pack", etc.
    bool isVanilla = false;
    QStringList dllOverrides; // Extra manual overrides, e.g. "winhttp=n,b"
    QList<ModEntry> mods;
    QString collection;       // The Nexus collection this pack is made from, until all of it is here
    int collectionSize = 0;
    QList<WantedFile> wanted; // What is left of it

    QJsonObject toJson() const {
        QJsonArray arr, ovs, left;
        for (const ModEntry &m : mods) arr.append(m.toJson());
        for (const QString &o : dllOverrides) ovs.append(o);
        QJsonObject obj{
            {"name", name},
            {"isVanilla", isVanilla},
            {"dllOverrides", ovs},
            {"mods", arr},
        };
        for (const WantedFile &w : wanted) left.append(w.toJson());
        if (!left.isEmpty())
            obj.insert("collection", QJsonObject{{"name", collection}, {"size", collectionSize}, {"wanted", left}});
        return obj;
    }

    static ProfileEntry fromJson(const QJsonObject &obj) {
        ProfileEntry p;
        p.name = obj.value("name").toString("Default");
        p.isVanilla = obj.value("isVanilla").toBool(false);
        for (const QJsonValue &v : obj.value("dllOverrides").toArray()) p.dllOverrides << v.toString();
        for (const QJsonValue &v : obj.value("mods").toArray()) p.mods.append(ModEntry::fromJson(v.toObject()));
        const QJsonObject from = obj.value("collection").toObject();
        p.collection = from.value("name").toString();
        p.collectionSize = from.value("size").toInt();
        for (const QJsonValue &v : from.value("wanted").toArray()) p.wanted.append(WantedFile::fromJson(v.toObject()));
        return p;
    }
};

struct StorePackage {
    QString fullName;        // "Namespace-Name"
    QString name;
    QString owner;
    QString latestVersion;
    QString description;
    QString downloadUrl;
    QString packageUrl;
    QString iconUrl;
    QString dateUpdated;
    QString source;          // "thunderstore" or "nexus"
    QStringList categories;
    QStringList dependencies;
    int downloads = 0;
    int ratingScore = 0;
    bool deprecated = false;
    bool installed = false;

    QJsonObject toJson() const {
        QJsonArray cats, deps;
        for (const QString &c : categories) cats.append(c);
        for (const QString &d : dependencies) deps.append(d);
        return {
            {"fullName", fullName},
            {"name", name},
            {"owner", owner},
            {"latestVersion", latestVersion},
            {"description", description},
            {"downloadUrl", downloadUrl},
            {"packageUrl", packageUrl},
            {"iconUrl", iconUrl},
            {"dateUpdated", dateUpdated},
            {"source", source},
            {"categories", cats},
            {"dependencies", deps},
            {"downloads", downloads},
            {"ratingScore", ratingScore},
            {"deprecated", deprecated},
            {"installed", installed},
        };
    }

    QVariantMap toVariantMap() const { return toJson().toVariantMap(); }
};

struct ConfigField {
    QString filePath;
    QString fileName;
    QString section;
    QString key;
    QString value;
    QString valueType;       // "bool", "number", "string"
    QString description;
    QString defaultValue;
    QStringList choices;     // "# Acceptable values:" in a BepInEx file
    bool multiple = false;   // Several of the choices at once, separated by commas
    QString minimum;         // "# Acceptable value range: From X to Y", as written
    QString maximum;
    bool whole = false;      // A whole number: Int32 and the like

    // Why a value would not do, or nothing when it does.
    QString refusal(const QString &candidate) const;

    QVariantMap toVariantMap() const {
        return {
            {"filePath", filePath},
            {"fileName", fileName},
            {"section", section},
            {"key", key},
            {"value", value},
            {"valueType", valueType},
            {"description", description},
            {"defaultValue", defaultValue},
            {"choices", choices},
            {"multiple", multiple},
            {"minimum", minimum},
            {"maximum", maximum},
            {"whole", whole},
        };
    }
};

struct ProtonReport {
    bool isProton = false;
    bool prefixExists = false;
    bool prefixPatched = false;
    bool steamLaunchWired = false;
    QString prefixPath;
    QString userRegPath;
    QString wrapperScriptPath;
    QStringList detectedDlls;
    QStringList effectiveOverrides;
    QString steamLaunchOption;
    QString currentSteamOption;
    QString summary;

    QJsonObject toJson() const {
        QJsonArray dlls, ovs;
        for (const QString &d : detectedDlls) dlls.append(d);
        for (const QString &o : effectiveOverrides) ovs.append(o);
        return {
            {"isProton", isProton},
            {"prefixExists", prefixExists},
            {"prefixPatched", prefixPatched},
            {"steamLaunchWired", steamLaunchWired},
            {"prefixPath", prefixPath},
            {"userRegPath", userRegPath},
            {"wrapperScriptPath", wrapperScriptPath},
            {"detectedDlls", dlls},
            {"effectiveOverrides", ovs},
            {"steamLaunchOption", steamLaunchOption},
            {"currentSteamOption", currentSteamOption},
            {"summary", summary},
        };
    }

    QVariantMap toVariantMap() const { return toJson().toVariantMap(); }
};
