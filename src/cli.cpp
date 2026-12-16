#include "cli.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>

#include "deployer.h"
#include "packsync.h"
#include "protonbridge.h"

namespace {

void printJson(const QJsonValue &val) {
    QTextStream out(stdout);
    const QJsonDocument doc = val.isArray() ? QJsonDocument(val.toArray()) : QJsonDocument(val.toObject());
    out << doc.toJson(QJsonDocument::Indented);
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
        << "  modbox snapshot export <game> <dest> [--profile <name>] [--json]\n"
        << "  modbox snapshot import <game> <bundle> [--profile <name>] [--json]\n"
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

bool findGame(const QList<GameEntry> &games, const QString &query, GameEntry *out) {
    const QString q = query.trimmed().toLower();
    for (const GameEntry &g : games) {
        if (g.id.toLower() == q || g.appId == query.trimmed() || g.title.toLower() == q) {
            *out = g;
            return true;
        }
    }
    for (const GameEntry &g : games) {
        if (g.title.toLower().contains(q) || g.id.toLower().contains(q)) {
            *out = g;
            return true;
        }
    }
    return false;
}

QList<GameEntry> loadEnrichedGames(const DiscoveryPaths &paths, const Deployer &deployer) {
    QList<GameEntry> games = GameDiscovery::discoverAll(paths);
    for (GameEntry &g : games) {
        const GameModState st = deployer.loadState(g.id);
        g.activeProfile = st.activeProfile;
        g.deployedProfile = st.deployedProfile;
        if (!st.thunderstoreSlugOverride.isEmpty())
            g.thunderstoreSlug = st.thunderstoreSlugOverride;
        if (!st.nexusDomainOverride.isEmpty())
            g.nexusDomain = st.nexusDomainOverride;
        if (!st.loaderTypeOverride.isEmpty())
            g.loaderType = st.loaderTypeOverride;
        if (!st.customLaunchCommand.isEmpty())
            g.customLaunchCommand = st.customLaunchCommand;
        if (const ProfileEntry *p = st.findProfile(st.activeProfile)) {
            g.totalModCount = p->mods.size();
            int enabled = 0, conflicts = 0;
            for (const ModEntry &m : p->mods) {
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
    return commands.contains(cmd);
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
        g.loaderType = optionValue(arguments, "--loader", GameDiscovery::detectLoaderType(dirPath, title));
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
            return 1;
        }
        QString error;
        if (!deployer.setActiveProfile(game.id, pos[2], &error)) {
            err << error << "\n";
            return 1;
        }
        DeployResult deployRes;
        const bool shouldDeploy = arguments.contains("--deploy");
        if (shouldDeploy) {
            deployRes = deployer.deployProfile(game, pos[2], arguments.contains("--auto-proton"));
            if (!deployRes.ok) {
                err << deployRes.message << "\n";
                return 1;
            }
        }
        const QJsonObject res = {
            {"ok", true},
            {"gameId", game.id},
            {"profile", pos[2]},
            {"deployed", shouldDeploy},
            {"filesDeployed", deployRes.filesDeployed},
            {"message", shouldDeploy ? deployRes.message : QStringLiteral("Switched active profile to ") + pos[2]},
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
            return 1;
        }
        const QString prof = pos.size() >= 3 ? pos[2] : game.activeProfile;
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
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
            if (!ProtonBridge::patchUserReg(report.userRegPath, report.effectiveOverrides, &error)) {
                err << error << "\n";
                return 1;
            }
            report = ProtonBridge::inspect(game, prof ? *prof : ProfileEntry{}, deployer.dataRoot());
        } else if (arguments.contains("--unpatch")) {
            if (report.prefixExists && !ProtonBridge::unpatchUserReg(report.userRegPath, &error)) {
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
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
            return 1;
        }
        const QString prof = optionValue(arguments, "--profile", game.activeProfile);
        ModEntry installed;
        QString error;
        if (!deployer.installFromPath(game, prof, pos[2], ModEntry{}, &installed, &error)) {
            err << error << "\n";
            return 1;
        }
        if (json)
            printJson(installed.toJson());
        else
            out << "Installed " << installed.name << " (" << installed.files.size() << " files) into " << prof << "\n";
        return 0;
    }

    if (cmd == "snapshot") {
        if (pos.size() < 4) {
            err << "Usage: modbox snapshot export|import <game> <path> [--profile <name>] [--json]\n";
            return 1;
        }
        const QString sub = pos[1];
        GameEntry game;
        if (!findGame(games, pos[2], &game)) {
            err << "Game not found: " << pos[2] << "\n";
            return 1;
        }
        const QString filePath = pos[3];
        const QString prof = optionValue(arguments, "--profile", game.activeProfile);
        QString error;
        if (sub == "export") {
            const GameModState st = deployer.loadState(game.id);
            const ProfileEntry *p = st.findProfile(prof);
            if (!p) {
                err << "Profile not found: " << prof << "\n";
                return 1;
            }
            const bool ok = filePath.endsWith(".json", Qt::CaseInsensitive)
                                ? PackSync::exportSnapshotJson(game, *p, deployer.dataRoot(), filePath, &error)
                                : PackSync::exportUniversalBundleZip(game, *p, deployer, filePath, &error);
            if (!ok) {
                err << error << "\n";
                return 1;
            }
            if (json)
                printJson(QJsonObject{{"ok", true}, {"path", filePath}, {"profile", p->name}});
            else
                out << "Exported pack to " << filePath << "\n";
            return 0;
        }
        if (sub == "import") {
            QString summary;
            if (!PackSync::importUniversalBundle(game, optionValue(arguments, "--profile"), filePath, deployer, &summary, &error)) {
                err << error << "\n";
                return 1;
            }
            if (json)
                printJson(QJsonObject{{"ok", true}, {"summary", summary}});
            else
                out << summary << "\n";
            return 0;
        }
        err << "Unknown snapshot action: " << sub << "\n";
        return 1;
    }

    if (cmd == "launch") {
        if (pos.size() < 2) {
            err << "Usage: modbox launch <game> [--profile <name>]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game)) {
            err << "Game not found: " << pos[1] << "\n";
            return 1;
        }
        const QString prof = optionValue(arguments, "--profile", game.activeProfile);
        const DeployResult dep = deployer.deployProfile(game, prof, true);
        if (!dep.ok) {
            err << dep.message << "\n";
            return 1;
        }
        if (!game.customLaunchCommand.isEmpty()) {
#ifdef Q_OS_WIN
            QProcess::startDetached("cmd.exe", {"/C", game.customLaunchCommand}, game.installPath);
#else
            QProcess::startDetached("/bin/sh", {"-c", game.customLaunchCommand}, game.installPath);
#endif
        } else if (!game.isProton && prof.compare("Vanilla", Qt::CaseInsensitive) != 0
                   && QFileInfo::exists(game.installPath + "/run_bepinex.sh")) {
            QProcess proc;
            proc.setProgram("/bin/sh");
            proc.setArguments({"./run_bepinex.sh"});
            proc.setWorkingDirectory(game.installPath);
            if (!game.appId.isEmpty()) {
                QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
                env.insert("SteamAppId", game.appId);
                env.insert("SteamGameId", game.appId);
                proc.setProcessEnvironment(env);
            }
            proc.startDetached();
        } else if (!game.appId.isEmpty() && game.source == "Steam") {
#ifdef Q_OS_WIN
            QProcess::startDetached("cmd.exe", {"/C", "start", "", "steam://rungameid/" + game.appId});
#elif defined(Q_OS_MACOS)
            QProcess::startDetached("open", {"steam://rungameid/" + game.appId});
#else
            if (!QStandardPaths::findExecutable("steam").isEmpty())
                QProcess::startDetached("steam", {"-applaunch", game.appId});
            else
                QProcess::startDetached("xdg-open", {"steam://rungameid/" + game.appId});
#endif
        } else {
            err << "No launch command configured for " << game.title << ". Set one in Modbox Share & Settings.\n";
            return 1;
        }
        out << "Launched " << game.title << " (" << prof << ")\n";
        return 0;
    }

    err << "Unknown command: " << cmd << "\n";
    return 1;
}
