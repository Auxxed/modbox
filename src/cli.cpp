#include "cli.h"

#include "backend.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTextStream>
#include <QTimer>

#include "deployer.h"
#include "packsync.h"
#include "protonbridge.h"

namespace {

void printJson(const QJsonValue &val) {
    QTextStream out(stdout);
    const QJsonDocument doc = val.isArray() ? QJsonDocument(val.toArray()) : QJsonDocument(val.toObject());
    out << doc.toJson(QJsonDocument::Indented);
}

// Names come from mods; a terminal would obey the control characters in them.
QString shown(QString name) {
    name.removeIf([](QChar c) { return c.category() == QChar::Other_Control; });
    return name;
}

// The window calls these two packs Original and Modded.
QString packNamed(const GameModState &state, const QString &typed) {
    if (state.findProfile(typed))
        return typed;
    if (typed.compare("Original", Qt::CaseInsensitive) == 0)
        return QStringLiteral("Vanilla");
    if (typed.compare("Modded", Qt::CaseInsensitive) == 0)
        return QStringLiteral("Default");
    return typed;
}

bool isPackFile(const QString &path) {
    return path.endsWith(".modbox.zip", Qt::CaseInsensitive) || path.endsWith(".modbox.json", Qt::CaseInsensitive)
           || path.endsWith(".r2z", Qt::CaseInsensitive);
}

void printHelp() {
    QTextStream out(stdout);
    out << "modbox " << MODBOX_VERSION << " — Catch-all Omarchy-native mod manager\n\n"
        << "Usage:\n"
        << "  modbox [open]                                       Launch desktop app\n"
        << "  modbox list [--json]                                List discovered games\n"
        << "  modbox status [--json]                              Compact bar/script status\n"
        << "  modbox profiles <game> [--json]                     List profiles for a game\n"
        << "  modbox switch <game> <profile> [--deploy] [--auto-proton] [--json]\n"
        << "  modbox deploy <game> [profile] [--auto-proton] [--json]\n"
        << "  modbox undeploy <game> [--unpatch-proton] [--json]\n"
        << "  modbox proton <game> [--patch | --unpatch] [--json]\n"
        << "  modbox install <game> <path> [--profile <name>] [--json]\n"
        << "  modbox add-game <title> <path> [--loader <type>] [--thunderstore <slug>] [--nexus <domain>] [--launch <cmd>] [--json]\n"
        << "  modbox snapshot export <game> <dest.modbox.zip|.json|.r2z> [--profile <name>] [--json]\n"
        << "  modbox snapshot import <game> <pack file> [--profile <name>] [--json]\n"
        << "  modbox launch <game> [--profile <name>]\n"
        << "  modbox --version | --help\n";
}

QString optionValue(const QStringList &args, const QString &flag, const QString &fallback = {}) {
    const int idx = args.indexOf(flag);
    if (idx >= 0 && idx + 1 < args.size())
        return args[idx + 1];
    return fallback;
}

QStringList positionalArgs(const QStringList &args) {
    static const QSet<QString> valueFlags = {
        "--profile", "--loader", "--thunderstore", "--nexus", "--launch", "--data-dir",
    };
    QStringList pos;
    for (int i = 1; i < args.size(); ++i) {
        if (valueFlags.contains(args[i])) {
            ++i;
            continue;
        }
        if (args[i].startsWith("--"))
            continue;
        pos << args[i];
    }
    return pos;
}

// An exact ID, Steam ID or title, or else a part of a title that fits one game only: these commands
// change game folders, so a guess between two games is an error.
bool findGame(const QList<GameEntry> &games, const QString &query, GameEntry *out, QTextStream &err) {
    const QString q = query.trimmed();
    QList<GameEntry> similar;
    for (const GameEntry &g : games) {
        if (!q.isEmpty() && (g.id.compare(q, Qt::CaseInsensitive) == 0 || g.appId == q || g.title.compare(q, Qt::CaseInsensitive) == 0)) {
            *out = g;
            return true;
        }
        if (!q.isEmpty() && g.title.contains(q, Qt::CaseInsensitive))
            similar.append(g);
    }
    if (similar.size() == 1) {
        *out = similar.first();
        return true;
    }
    if (similar.isEmpty()) {
        err << "Game not found: " << query << "\n";
        return false;
    }
    err << "More than one game matches \"" << query << "\". Use the ID:\n";
    for (const GameEntry &g : std::as_const(similar))
        err << "  " << g.id << "\t" << g.title << "\n";
    return false;
}

QList<GameEntry> loadEnrichedGames(const DiscoveryPaths &paths, const Deployer &deployer) {
    QList<GameEntry> games = GameDiscovery::discoverAll(paths);
    for (GameEntry &g : games) {
        const GameModState st = deployer.loadState(g.id);
        g.activeProfile = st.activeProfile;
        g.deployedProfile = st.deployedProfile;
        if (!st.thunderstoreSlugOverride.isEmpty()) {
            g.thunderstoreSlug = st.thunderstoreSlugOverride;
            g.loaderType = GameDiscovery::loaderTypeFor(g.loaderType, g.thunderstoreSlug);
        }
        if (!st.nexusDomainOverride.isEmpty())
            g.nexusDomain = st.nexusDomainOverride;
        g.loaderType = st.loaderTypeOverride.isEmpty() ? Backend::loaderTypeIn(st, g.loaderType) : st.loaderTypeOverride;
        if (!st.customLaunchCommand.isEmpty())
            g.customLaunchCommand = st.customLaunchCommand;
        if (const ProfileEntry *p = st.findProfile(st.activeProfile)) {
            g.totalModCount = p->mods.size();
            int enabled = 0, conflicts = 0;
            for (const ModEntry &m : p->mods) {
                if (m.id.startsWith(Deployer::packSettingsPrefix())) {
                    --g.totalModCount;
                    continue;
                }
                if (m.enabled)
                    ++enabled;
                if (!m.conflicts.isEmpty())
                    ++conflicts;
            }
            g.enabledModCount = enabled;
            g.conflictCount = conflicts;
        }
    }
    return games;
}

// The file name decides the format: .json is a list, .r2z is for r2modman and Gale, and anything
// else is a Modbox pack with all its files.
int exportSnapshot(const GameEntry &game, const QString &path, const QString &profileName, const Deployer &deployer, bool json) {
    QTextStream out(stdout), err(stderr);
    const GameModState state = deployer.loadState(game.id);
    const ProfileEntry *profile = state.findProfile(profileName);
    if (!profile) {
        err << "Profile not found: " << profileName << "\n";
        return 1;
    }
    QString error;
    QStringList leftOut;
    const bool ok = path.endsWith(".json", Qt::CaseInsensitive) ? PackSync::exportSnapshotJson(game, *profile, path, &error)
                    : path.endsWith(".r2z", Qt::CaseInsensitive) ? PackSync::exportR2z(game, *profile, path, &leftOut, &error)
                                                                 : PackSync::exportUniversalBundleZip(game, *profile, deployer, path, &error);
    if (!ok) {
        err << error << "\n";
        return 1;
    }
    if (json) {
        printJson(QJsonObject{{"ok", true}, {"path", path}, {"profile", profile->name}, {"leftOut", QJsonArray::fromStringList(leftOut)}});
    } else {
        out << "Exported pack to " << path << "\n";
        if (!leftOut.isEmpty())
            out << "Not in it, because they aren't from Thunderstore: " << leftOut.join(", ") << "\n";
    }
    return 0;
}

// Exits with 1 when any mod is missing, even though the rest is installed.
int importSnapshot(const GameEntry &game, const QString &path, const QString &profileName, const Deployer &deployer, bool json) {
    QTextStream out(stdout), err(stderr);
    PackContents pack;
    PackInstall install;
    QString error;
    if (!PackSync::readPack(game, path, deployer.dataRoot(), &pack, &error)) {
        err << error << "\n";
        return 1;
    }
    error = PackSync::refusal(game, pack, deployer.dataRoot());
    const QString previousProfile = deployer.loadState(game.id).activeProfile;
    if (!error.isEmpty() || !PackSync::installPack(game, profileName, pack, deployer, &install, &error)) {
        err << error << "\n";
        return 1;
    }

    StoreClient store(deployer.dataRoot() + "/cache");
    const int total = int(install.downloads.size());
    for (int i = 0; i < total; ++i) {
        const PackMod &mod = install.downloads[i];
        const QString archive = deployer.dataRoot() + "/downloads/"
                                + Deployer::sanitizeModId(mod.pkg.fullName + "-" + mod.pkg.latestVersion) + ".zip";
        err << "Downloading " << mod.pkg.name << " (" << i + 1 << " of " << total << ")\n";
        err.flush();
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            QEventLoop loop;
            const auto finished = QObject::connect(&store, &StoreClient::downloadFinished, &loop, [&] { ok = true; loop.quit(); });
            const auto failed = QObject::connect(&store, &StoreClient::downloadError, &loop, [&](const QString &, const QString &message) {
                error = message;
                loop.quit();
            });
            QTimer::singleShot(0, &loop, [&] { store.downloadToFile(mod.pkg.downloadUrl, archive); });
            loop.exec();
            QObject::disconnect(finished);
            QObject::disconnect(failed);
            ok = ok && PackSync::installDownloaded(game, install.profileName, mod, archive, deployer, &error);
            QFile::remove(archive);
        }
        if (ok) {
            ++install.installed;
        } else {
            install.failed << mod.pkg.name;
            err << mod.pkg.name << " failed: " << error << "\n";
        }
    }
    int settings = 0;
    if (install.installed == 0 && !pack.mods.isEmpty()) {
        // Nothing arrived, so don't leave an empty pack behind.
        // ...unless the user put something into it meanwhile.
        const GameModState state = deployer.loadState(game.id);
        const ProfileEntry *made = state.findProfile(install.profileName);
        if (made && made->mods.isEmpty()) {
            if (state.activeProfile == install.profileName)
                deployer.setActiveProfile(game.id, previousProfile);
            deployer.deleteProfile(game.id, install.profileName);
        }
        install.profileName.clear();
    } else {
        settings = PackSync::finishPack(game, install.profileName, pack, deployer);
    }

    const qsizetype listed = pack.mods.size() + pack.unavailable.size();
    const bool ok = install.installed == listed;
    if (json) {
        printJson(QJsonObject{{"ok", ok},
                              {"profile", install.profileName},
                              {"listed", listed},
                              {"installed", install.installed},
                              {"settings", settings},
                              {"failed", QJsonArray::fromStringList(install.failed)},
                              {"unavailable", QJsonArray::fromStringList(pack.unavailable)},
                              {"skippedFiles", pack.skippedFiles}});
    } else {
        if (install.profileName.isEmpty())
            out << "Nothing in this pack could be installed\n";
        else
            out << "Imported " << install.profileName << ": " << install.installed << " of " << listed << " mods, "
                << settings << " settings files\nRun modbox deploy \"" << game.title << "\" \"" << install.profileName
                << "\" to put it into the game.\n";
        if (!install.failed.isEmpty())
            out << "Couldn't be installed: " << install.failed.join(", ") << "\n";
        if (!pack.unavailable.isEmpty())
            out << "Not on Thunderstore: " << pack.unavailable.join(", ") << "\n";
    }
    return ok ? 0 : 1;
}

} // namespace

bool Cli::handles(const QStringList &arguments) {
    if (arguments.size() < 2)
        return false;
    const QString cmd = arguments[1];
    if (cmd == "open")
        return false;
    static const QSet<QString> commands = {
        "list", "status", "profiles", "switch", "deploy", "undeploy",
        "proton", "install", "add-game", "snapshot", "launch",
        "--help", "-h", "help", "--version", "-v",
    };
    // Qt's own options and nxm:// links belong to the window. Anything else is a mistyped command.
    return commands.contains(cmd) || (!cmd.startsWith('-') && !cmd.contains("://"));
}

int Cli::run(const QStringList &arguments, const DiscoveryPaths &paths, const QString &dataRootArg) {
    const QString cmd = arguments.value(1);
    const bool json = arguments.contains("--json");
    const QString overrideDataDir = optionValue(arguments, "--data-dir", dataRootArg);
    const Deployer deployer(overrideDataDir);
    const QStringList pos = positionalArgs(arguments);
    QTextStream out(stdout);
    QTextStream err(stderr);

    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        printHelp();
        return 0;
    }
    if (cmd == "--version" || cmd == "-v") {
        out << "modbox " << MODBOX_VERSION << "\n";
        return 0;
    }

    if (cmd == "list") {
        const QList<GameEntry> games = loadEnrichedGames(paths, deployer);
        if (json) {
            QJsonArray arr;
            for (const GameEntry &g : games)
                arr.append(g.toJson());
            printJson(arr);
        } else {
            for (const GameEntry &g : games) {
                out << g.id << "\t" << g.title << "\t[" << g.source << "/" << g.loaderType << "]\tprofile="
                    << g.activeProfile << "\tdeployed=" << (g.deployedProfile.isEmpty() ? "none" : g.deployedProfile)
                    << "\tmods=" << g.enabledModCount << "/" << g.totalModCount << "\n";
            }
        }
        return 0;
    }

    if (cmd == "status") {
        const QList<GameEntry> games = loadEnrichedGames(paths, deployer);
        QJsonArray gamesArr;
        int totalMods = 0;
        int activeModdedGames = 0;
        int totalConflicts = 0;
        for (const GameEntry &g : games) {
            const GameModState st = deployer.loadState(g.id);
            QJsonArray profNames;
            for (const ProfileEntry &p : st.profiles)
                profNames.append(p.name);
            QJsonObject obj = g.toJson();
            obj.insert("profiles", profNames);
            gamesArr.append(obj);
            totalMods += g.enabledModCount;
            totalConflicts += g.conflictCount;
            if (!g.deployedProfile.isEmpty() && g.deployedProfile.compare("Vanilla", Qt::CaseInsensitive) != 0)
                ++activeModdedGames;
        }
        const QJsonObject summary = {
            {"version", MODBOX_VERSION},
            {"gameCount", games.size()},
            {"activeModdedGames", activeModdedGames},
            {"enabledMods", totalMods},
            {"conflicts", totalConflicts},
            {"games", gamesArr},
        };
        if (json) {
            printJson(summary);
        } else {
            out << "Games: " << games.size() << " | Deployed modded: " << activeModdedGames
                << " | Enabled mods: " << totalMods << " | Conflicts: " << totalConflicts << "\n";
        }
        return 0;
    }

    if (cmd == "add-game") {
        if (pos.size() < 3) {
            err << "Usage: modbox add-game <title> <path> [--loader <type>] [--thunderstore <slug>] [--nexus <domain>] [--launch <cmd>]\n";
            return 1;
        }
        const QString title = pos[1];
        const QString dirPath = QDir::cleanPath(QFileInfo(pos[2]).absoluteFilePath());
        if (!QDir(dirPath).exists()) {
            err << "Game directory does not exist: " << dirPath << "\n";
            return 1;
        }
        QList<GameEntry> custom = GameDiscovery::loadCustomGames(paths.customGamesJson);
        GameEntry g;
        g.id = GameDiscovery::makeGameId("custom", title);
        g.title = title;
        g.source = optionValue(arguments, "--loader") == "Recomp" ? QStringLiteral("Recomp") : QStringLiteral("Custom");
        g.installPath = dirPath;
        g.loaderType = optionValue(arguments, "--loader");
        g.thunderstoreSlug = optionValue(arguments, "--thunderstore");
        g.nexusDomain = optionValue(arguments, "--nexus");
        g.customLaunchCommand = optionValue(arguments, "--launch");
        g.isCustom = true;
        GameDiscovery::enrichMetadata(&g);

        bool replaced = false;
        for (GameEntry &existing : custom) {
            if (existing.id == g.id) {
                existing = g;
                replaced = true;
                break;
            }
        }
        if (!replaced)
            custom.append(g);
        if (!GameDiscovery::saveCustomGames(paths.customGamesJson, custom)) {
            err << "Failed to save custom games file.\n";
            return 1;
        }
        if (json)
            printJson(g.toJson());
        else
            out << "Added game " << g.id << " (" << g.title << ") at " << g.installPath << "\n";
        return 0;
    }

    const QList<GameEntry> games = loadEnrichedGames(paths, deployer);

    if (cmd == "profiles") {
        if (pos.size() < 2) {
            err << "Usage: modbox profiles <game> [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const GameModState st = deployer.loadState(game.id);
        if (json) {
            printJson(st.toJson());
        } else {
            for (const ProfileEntry &p : st.profiles) {
                const bool isAct = p.name == st.activeProfile;
                const bool isDep = p.name == st.deployedProfile;
                out << (isAct ? "* " : "  ") << p.name << "\t(" << p.mods.size() << " mods)"
                    << (isDep ? " [deployed]" : "") << "\n";
            }
        }
        return 0;
    }

    if (cmd == "switch") {
        if (pos.size() < 3) {
            err << "Usage: modbox switch <game> <profile> [--deploy] [--auto-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        QString error;
        const QString pack = packNamed(deployer.loadState(game.id), pos[2]);
        if (!deployer.setActiveProfile(game.id, pack, &error)) {
            err << error << "\n";
            return 1;
        }
        DeployResult deployRes;
        const bool shouldDeploy = arguments.contains("--deploy");
        if (shouldDeploy) {
            deployRes = deployer.deployProfile(game, pack, arguments.contains("--auto-proton"));
            if (!deployRes.ok) {
                err << deployRes.message << "\n";
                return 1;
            }
        }
        const QJsonObject res = {
            {"ok", true},
            {"gameId", game.id},
            {"profile", pack},
            {"deployed", shouldDeploy},
            {"filesDeployed", deployRes.filesDeployed},
            {"message", shouldDeploy ? deployRes.message : QStringLiteral("Switched to %1. Run modbox deploy to put it into the game.").arg(pack)},
        };
        if (json)
            printJson(res);
        else
            out << res.value("message").toString() << "\n";
        return 0;
    }

    if (cmd == "deploy") {
        if (pos.size() < 2) {
            err << "Usage: modbox deploy <game> [profile] [--auto-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const QString prof = pos.size() >= 3 ? packNamed(deployer.loadState(game.id), pos[2]) : game.activeProfile;
        const DeployResult res = deployer.deployProfile(game, prof, arguments.contains("--auto-proton"));
        if (!res.ok) {
            err << res.message << "\n";
            return 1;
        }
        const QJsonObject obj = {
            {"ok", true},
            {"gameId", game.id},
            {"profile", prof},
            {"filesDeployed", res.filesDeployed},
            {"backupsCreated", res.backupsCreated},
            {"conflictsResolved", res.conflictsResolved},
            {"message", res.message},
        };
        if (json)
            printJson(obj);
        else
            out << res.message << "\n";
        return 0;
    }

    if (cmd == "undeploy") {
        if (pos.size() < 2) {
            err << "Usage: modbox undeploy <game> [--unpatch-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const DeployResult res = deployer.undeploy(game, arguments.contains("--unpatch-proton"));
        if (json)
            printJson(QJsonObject{{"ok", res.ok}, {"gameId", game.id}, {"message", res.message}});
        else
            out << res.message << "\n";
        return res.ok ? 0 : 1;
    }

    if (cmd == "proton") {
        if (pos.size() < 2) {
            err << "Usage: modbox proton <game> [--patch | --unpatch] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const GameModState st = deployer.loadState(game.id);
        const ProfileEntry *prof = st.findProfile(st.activeProfile);
        ProtonReport report = ProtonBridge::inspect(game, prof ? *prof : ProfileEntry{}, deployer.dataRoot());

        QString error;
        if (arguments.contains("--patch")) {
            if (!report.prefixExists) {
                err << "Proton prefix user.reg not found for " << game.title << "\n";
                return 1;
            }
            if (!ProtonBridge::patchUserReg(report.userRegPath, game.id, report.effectiveOverrides, &error)) {
                err << error << "\n";
                return 1;
            }
            report = ProtonBridge::inspect(game, prof ? *prof : ProfileEntry{}, deployer.dataRoot());
        } else if (arguments.contains("--unpatch")) {
            if (report.prefixExists && !ProtonBridge::unpatchUserReg(report.userRegPath, game.id, &error)) {
                err << error << "\n";
                return 1;
            }
            report = ProtonBridge::inspect(game, prof ? *prof : ProfileEntry{}, deployer.dataRoot());
        }

        if (json) {
            printJson(report.toJson());
        } else {
            out << report.summary << "\n"
                << "Launch option: " << report.steamLaunchOption << "\n"
                << "Prefix patched: " << (report.prefixPatched ? "yes" : "no") << "\n";
        }
        return 0;
    }

    if (cmd == "install") {
        if (pos.size() < 3) {
            err << "Usage: modbox install <game> <path> [--profile <name>] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const QString prof = packNamed(deployer.loadState(game.id), optionValue(arguments, "--profile", game.activeProfile));
        if (isPackFile(pos[2]))
            return importSnapshot(game, pos[2], optionValue(arguments, "--profile"), deployer, json);
        ModEntry installed;
        QString error;
        if (!deployer.installFromPath(game, prof, pos[2], ModEntry{}, &installed, &error)) {
            err << error << "\n";
            return 1;
        }
        if (json)
            printJson(installed.toJson());
        else
            out << "Added " << shown(installed.name) << " (" << installed.files.size() << " files) to the pack " << prof
                << ".\nRun modbox deploy \"" << game.title << "\" to put it into the game.\n";
        return 0;
    }

    if (cmd == "snapshot") {
        if (pos.size() < 4) {
            err << "Usage: modbox snapshot export|import <game> <path> [--profile <name>] [--json]\n";
            return 1;
        }
        const QString sub = pos[1];
        GameEntry game;
        if (!findGame(games, pos[2], &game, err)) {
            return 1;
        }
        if (sub == "export")
            return exportSnapshot(game, pos[3], optionValue(arguments, "--profile", game.activeProfile), deployer, json);
        if (sub == "import")
            return importSnapshot(game, pos[3], optionValue(arguments, "--profile"), deployer, json);
        err << "Unknown snapshot action: " << sub << "\n";
        return 1;
    }

    if (cmd == "launch") {
        if (pos.size() < 2) {
            err << "Usage: modbox launch <game> [--profile <name>]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err)) {
            return 1;
        }
        const QString prof = packNamed(deployer.loadState(game.id), optionValue(arguments, "--profile", game.activeProfile));
        const DeployResult dep = deployer.deployProfile(game, prof, true);
        if (!dep.ok) {
            err << dep.message << "\n";
            return 1;
        }
        if (!game.customLaunchCommand.isEmpty()) {
            QProcess::startDetached("/bin/sh", {"-c", game.customLaunchCommand}, game.installPath);
        } else if (!game.appId.isEmpty() && game.source == "Steam") {
            QProcess::startDetached("steam", {"-applaunch", game.appId});
        } else {
            err << "No launch command configured for " << game.title << ". Set one in Modbox Share & Settings.\n";
            return 1;
        }
        out << "Launched " << game.title << " (" << prof << ")\n";
        return 0;
    }

    err << "Unknown command: " << cmd << "\nRun modbox --help to see them all.\n";
    return 1;
}
