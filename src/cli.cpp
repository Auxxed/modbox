#include "cli.h"

#include "backend.h"

#include <QDir>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QSet>
#include <QTextStream>
#include <QTimer>

#include "deployer.h"
#include "pathsafety.h"
#include "gamewatch.h"
#include "loadorder.h"
#include "logreader.h"
#include "packsync.h"
#include "pluginfile.h"
#include "protonbridge.h"
#include "savegames.h"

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
        << "  modbox mods <game> [--profile <name>] [--json]      List mods in load order\n"
        << "  modbox conflicts <game> [--profile <name>] [--json] Inspect overlapping mod files\n"
        << "  modbox sort <game> [--deploy] [--auto-proton] [--json] Automatically sort mod load order\n"
        << "  modbox toggle <game> <mod> [--on|--off] [--profile <name>] [--deploy] [--auto-proton] [--json]\n"
        << "  modbox remove <game> <mod> [--profile <name>] [--deploy] [--auto-proton] [--json]\n"
        << "  modbox log <game> [--lines <n>] [--json]            Show recent mod loader log lines\n"
        << "  modbox doctor [game] [--json]                       Check game health, links, and Proton setup\n"
        << "  modbox switch <game> <profile> [--deploy] [--auto-proton] [--json]\n"
        << "  modbox deploy <game> [profile] [--auto-proton] [--json]\n"
        << "  modbox undeploy <game> [--unpatch-proton] [--json]\n"
        << "  modbox proton <game> [--patch | --unpatch] [--json]\n"
        << "  modbox install <game> <path> [--profile <name>] [--json]\n"
        << "  modbox add-game <title> <path> [--loader <type>] [--thunderstore <slug>] [--nexus <domain>] [--launch <cmd>] [--json]\n"
        << "  modbox snapshot export <game> <dest.modbox.zip|.json|.r2z> [--profile <name>] [--json]\n"
        << "  modbox snapshot import <game> <pack file> [--profile <name>] [--json]\n"
        << "  modbox launch <game> [--profile <name>]          Back up saves, put the mods in, start the game\n"
        << "  modbox saves <game> [--backup | --restore <id>] [--json]  List, make or put back copies of a game's saves\n"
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
        "--profile", "--loader", "--thunderstore", "--nexus", "--launch", "--data-dir", "--lines", "--restore",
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

bool rejectUnknownOptions(const QStringList &args,
                          const QSet<QString> &allowedFlags,
                          const QSet<QString> &allowedValueFlags,
                          QTextStream &err) {
    for (int i = 2; i < args.size(); ++i) {
        const QString &arg = args[i];
        if (!arg.startsWith('-'))
            continue;
        if (allowedValueFlags.contains(arg)) {
            if (i + 1 >= args.size()) {
                err << "Missing value for " << arg << "\n";
                return false;
            }
            ++i;
            continue;
        }
        if (allowedFlags.contains(arg))
            continue;
        err << "Unknown option: " << arg << "\n";
        return false;
    }
    return true;
}

// Modifying commands (toggle, remove) require an exact ID or exact name so a typo or short fragment
// never removes or flips the wrong mod. Near matches are listed as hints.
bool findModExact(const ProfileEntry &profile, const QString &query, ModEntry *out, QTextStream &err) {
    const QString q = query.trimmed();
    QList<ModEntry> near;
    for (const ModEntry &m : profile.mods) {
        if (m.id.startsWith(Deployer::packSettingsPrefix()))
            continue;
        if (!q.isEmpty() && (m.id.compare(q, Qt::CaseInsensitive) == 0 || m.name.compare(q, Qt::CaseInsensitive) == 0)) {
            *out = m;
            return true;
        }
        if (!q.isEmpty() && (m.name.contains(q, Qt::CaseInsensitive) || m.id.contains(q, Qt::CaseInsensitive)))
            near.append(m);
    }
    err << "Mod not found: " << query << "\n";
    if (!near.isEmpty()) {
        err << "Did you mean one of these? Use the exact name or ID:\n";
        for (const ModEntry &m : std::as_const(near))
            err << "  " << shown(m.id) << "\t" << shown(m.name) << "\n";
    }
    return false;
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
        const QString archive = childFile(deployer.dataRoot() + "/downloads",
                                           Deployer::sanitizeModId(mod.pkg.fullName + "-" + mod.pkg.latestVersion) + ".zip");
        if (archive.isEmpty()) {
            err << "Couldn't save the download of " << mod.pkg.name << "\n";
            return 1;
        }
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
        "list", "status", "profiles", "mods", "conflicts", "sort", "toggle", "remove", "log", "doctor",
        "switch", "deploy", "undeploy", "proton", "install", "add-game", "snapshot", "launch", "saves",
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
        const QList<GameEntry> games = Backend::gamesWithState(paths, deployer);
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
        const QList<GameEntry> games = Backend::gamesWithState(paths, deployer);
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
            const bool isEmptyPack = g.deployedProfile == g.activeProfile && g.enabledModCount == 0;
            if (!g.deployedProfile.isEmpty() && g.deployedProfile.compare("Vanilla", Qt::CaseInsensitive) != 0 && !isEmptyPack)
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
        if (QString error; !Backend::saveCustomGame(paths, deployer, &g, &error)) {
            err << error << "\n";
            return 1;
        }
        if (json)
            printJson(g.toJson());
        else
            out << "Added game " << g.id << " (" << g.title << ") at " << g.installPath << "\n";
        return 0;
    }

    const QList<GameEntry> games = Backend::gamesWithState(paths, deployer);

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

    if (cmd == "mods") {
        if (!rejectUnknownOptions(arguments, {"--json"}, {"--profile", "--data-dir"}, err))
            return 1;
        if (pos.size() < 2) {
            err << "Usage: modbox mods <game> [--profile <name>] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const GameModState st = deployer.loadState(game.id);
        const QString profName = packNamed(st, optionValue(arguments, "--profile", st.activeProfile));
        const ProfileEntry *prof = st.findProfile(profName);
        if (!prof) {
            err << "Profile not found: " << profName << "\n";
            return 1;
        }
        QList<ModEntry> sorted;
        for (const ModEntry &m : prof->mods) {
            if (!m.id.startsWith(Deployer::packSettingsPrefix()))
                sorted.append(m);
        }
        std::sort(sorted.begin(), sorted.end(), [](const ModEntry &a, const ModEntry &b) {
            return a.priority < b.priority;
        });
        if (json) {
            QJsonArray arr;
            for (const ModEntry &m : sorted)
                arr.append(m.toJson());
            printJson(QJsonObject{{"gameId", game.id}, {"profile", prof->name}, {"mods", arr}});
        } else {
            if (sorted.isEmpty())
                out << "No mods in " << prof->name << ".\n";
            for (const ModEntry &m : sorted) {
                out << (m.enabled ? "[on]  " : "[off] ")
                    << shown(m.id) << "\t" << shown(m.name) << " v" << shown(m.version)
                    << "\t(" << m.files.size() << " files"
                    << (m.conflicts.isEmpty() ? QString() : QStringLiteral(", %1 overlaps").arg(m.conflicts.size()))
                    << ")\n";
            }
        }
        return 0;
    }

    if (cmd == "conflicts") {
        if (!rejectUnknownOptions(arguments, {"--json"}, {"--profile", "--data-dir"}, err))
            return 1;
        if (pos.size() < 2) {
            err << "Usage: modbox conflicts <game> [--profile <name>] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const GameModState st = deployer.loadState(game.id);
        const QString profName = packNamed(st, optionValue(arguments, "--profile", st.activeProfile));
        const ProfileEntry *prof = st.findProfile(profName);
        if (!prof) {
            err << "Profile not found: " << profName << "\n";
            return 1;
        }
        QList<ModEntry> enabled;
        for (const ModEntry &m : prof->mods) {
            if (m.enabled && !m.id.startsWith(Deployer::packSettingsPrefix()))
                enabled.append(m);
        }
        std::sort(enabled.begin(), enabled.end(), [](const ModEntry &a, const ModEntry &b) {
            return a.priority < b.priority;
        });
        QHash<QString, QList<const ModEntry *>> ownersByPath;
        QHash<QString, QString> displayPath;
        for (const ModEntry &m : enabled) {
            for (const QString &f : m.files) {
                const QString key = f.toLower();
                if (!displayPath.contains(key))
                    displayPath.insert(key, f);
                ownersByPath[key].append(&m);
            }
        }
        QStringList keys = ownersByPath.keys();
        keys.sort();
        QJsonArray items;
        for (const QString &key : keys) {
            const QList<const ModEntry *> owners = ownersByPath.value(key);
            if (owners.size() < 2)
                continue;
            QJsonArray modIds, modNames;
            for (const ModEntry *o : owners) {
                modIds.append(o->id);
                modNames.append(o->name);
            }
            items.append(QJsonObject{
                {"path", displayPath.value(key)},
                {"winnerId", owners.last()->id},
                {"winnerName", owners.last()->name},
                {"modIds", modIds},
                {"modNames", modNames},
            });
        }
        if (json) {
            printJson(QJsonObject{{"gameId", game.id}, {"profile", prof->name}, {"conflictCount", items.size()}, {"items", items}});
        } else if (items.isEmpty()) {
            out << "No overlapping files in " << prof->name << ".\n";
        } else {
            for (const QJsonValue &v : items) {
                const QJsonObject item = v.toObject();
                QStringList names;
                for (const QJsonValue &n : item.value("modNames").toArray())
                    names << shown(n.toString());
                out << shown(item.value("path").toString()) << "\twinner=" << shown(item.value("winnerName").toString())
                    << "\tmods=[" << names.join(", ") << "]\n";
            }
        }
        return 0;
    }

    if (cmd == "sort") {
        if (!rejectUnknownOptions(arguments, {"--deploy", "--auto-proton", "--json"}, {"--data-dir"}, err))
            return 1;
        if (pos.size() < 2) {
            err << "Usage: modbox sort <game> [--deploy] [--auto-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const GameModState st = deployer.loadState(game.id);
        const ProfileEntry *prof = st.findProfile(st.activeProfile);
        if (!prof || prof->isVanilla) {
            err << "Cannot sort the Vanilla profile.\n";
            return 1;
        }
        LootMasterlist rules;
        if (const QString repo = LoadOrder::lootRepoFor(game); !repo.isEmpty()) {
            QByteArray answer;
            if (!LoadOrder::hasFreshRules(deployer.dataRoot(), repo)) {
                QNetworkAccessManager network;
                QNetworkRequest request(QUrl(LoadOrder::lootMasterlistUrl(repo, qEnvironmentVariable("MODBOX_LOOT_URL"))));
                request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Modbox/%1").arg(MODBOX_VERSION));
                request.setTransferTimeout(15000);
                const std::unique_ptr<QNetworkReply> reply(network.get(request));
                QEventLoop loop;
                QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
                loop.exec();
                if (reply->error() == QNetworkReply::NoError)
                    answer = reply->readAll();
            }
            if (!LoadOrder::takeRules(deployer.dataRoot(), repo, answer, &rules))
                err << "Couldn't download the sorting rules, so this only looks at what each mod needs.\n";
        }
        const SortResult sorted = LoadOrder::sortProfileMods(game, *prof, rules);
        QString error;
        if (sorted.movedCount > 0 && !deployer.reorderProfileMods(game.id, prof->name, sorted.orderedModIds, &error)) {
            err << error << "\n";
            return 1;
        }
        DeployResult deployRes;
        const bool shouldDeploy = arguments.contains("--deploy");
        if (shouldDeploy) {
            deployRes = deployer.deployProfile(game, prof->name, arguments.contains("--auto-proton"));
            if (!deployRes.ok) {
                err << deployRes.message << "\n";
                return 1;
            }
        }
        const QString msg = sorted.movedCount == 0
                                ? QStringLiteral("Load order is already sorted.")
                                : QStringLiteral("Sorted load order (%1 mods moved).").arg(sorted.movedCount);
        if (json) {
            printJson(QJsonObject{
                {"ok", true},
                {"gameId", game.id},
                {"profile", prof->name},
                {"movedCount", sorted.movedCount},
                {"order", QJsonArray::fromStringList(sorted.orderedModIds)},
                {"warnings", QJsonArray::fromStringList(sorted.warnings)},
                {"deployed", shouldDeploy},
                {"notice", deployRes.notice},
                {"message", msg},
            });
        } else {
            out << msg << "\n";
            for (const QString &w : sorted.warnings)
                out << "Warning: " << w << "\n";
            if (!shouldDeploy && sorted.movedCount > 0)
                out << "Run modbox deploy \"" << shown(game.title) << "\" to apply this order.\n";
            else if (!deployRes.notice.isEmpty())
                out << deployRes.notice << "\n";
        }
        return 0;
    }

    if (cmd == "toggle") {
        if (!rejectUnknownOptions(arguments, {"--on", "--off", "--deploy", "--auto-proton", "--json"}, {"--profile", "--data-dir"}, err))
            return 1;
        if (arguments.contains("--on") && arguments.contains("--off")) {
            err << "Use either --on or --off, not both.\n";
            return 1;
        }
        if (pos.size() < 3) {
            err << "Usage: modbox toggle <game> <mod> [--on|--off] [--profile <name>] [--deploy] [--auto-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const GameModState st = deployer.loadState(game.id);
        const QString profName = packNamed(st, optionValue(arguments, "--profile", st.activeProfile));
        const ProfileEntry *prof = st.findProfile(profName);
        if (!prof) {
            err << "Profile not found: " << profName << "\n";
            return 1;
        }
        ModEntry mod;
        if (!findModExact(*prof, pos[2], &mod, err))
            return 1;
        const bool nextEnabled = arguments.contains("--on") ? true : arguments.contains("--off") ? false : !mod.enabled;
        QString error;
        if (!deployer.setModEnabled(game.id, prof->name, mod.id, nextEnabled, &error)) {
            err << error << "\n";
            return 1;
        }
        DeployResult deployRes;
        const bool shouldDeploy = arguments.contains("--deploy");
        if (shouldDeploy) {
            deployRes = deployer.deployProfile(game, prof->name, arguments.contains("--auto-proton"));
            if (!deployRes.ok) {
                err << deployRes.message << "\n";
                return 1;
            }
        }
        const QJsonObject res{
            {"ok", true},
            {"gameId", game.id},
            {"profile", prof->name},
            {"modId", mod.id},
            {"enabled", nextEnabled},
            {"deployed", shouldDeploy},
            {"notice", deployRes.notice},
        };
        if (json) {
            printJson(res);
        } else {
            out << (nextEnabled ? "Enabled " : "Disabled ") << shown(mod.name) << " in " << prof->name << ".\n";
            if (shouldDeploy && !deployRes.notice.isEmpty())
                out << deployRes.notice << "\n";
            else if (!shouldDeploy)
                out << "Run modbox deploy \"" << shown(game.title) << "\" to put the change into the game.\n";
        }
        return 0;
    }

    if (cmd == "remove") {
        if (!rejectUnknownOptions(arguments, {"--deploy", "--auto-proton", "--json"}, {"--profile", "--data-dir"}, err))
            return 1;
        if (pos.size() < 3) {
            err << "Usage: modbox remove <game> <mod> [--profile <name>] [--deploy] [--auto-proton] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const GameModState st = deployer.loadState(game.id);
        const QString profName = packNamed(st, optionValue(arguments, "--profile", st.activeProfile));
        const ProfileEntry *prof = st.findProfile(profName);
        if (!prof) {
            err << "Profile not found: " << profName << "\n";
            return 1;
        }
        ModEntry mod;
        if (!findModExact(*prof, pos[2], &mod, err))
            return 1;
        QString error;
        if (!deployer.removeMod(game.id, prof->name, mod.id, &error)) {
            err << error << "\n";
            return 1;
        }
        DeployResult deployRes;
        const bool shouldDeploy = arguments.contains("--deploy");
        if (shouldDeploy) {
            deployRes = deployer.deployProfile(game, prof->name, arguments.contains("--auto-proton"));
            if (!deployRes.ok) {
                err << deployRes.message << "\n";
                return 1;
            }
        }
        const QJsonObject res{
            {"ok", true},
            {"gameId", game.id},
            {"profile", prof->name},
            {"modId", mod.id},
            {"deployed", shouldDeploy},
            {"notice", deployRes.notice},
        };
        if (json) {
            printJson(res);
        } else {
            out << "Removed " << shown(mod.name) << " from " << prof->name << ".\n";
            if (shouldDeploy && !deployRes.notice.isEmpty())
                out << deployRes.notice << "\n";
            else if (!shouldDeploy)
                out << "Run modbox deploy \"" << shown(game.title) << "\" to put the change into the game.\n";
        }
        return 0;
    }

    if (cmd == "log") {
        if (!rejectUnknownOptions(arguments, {"--json"}, {"--lines", "--data-dir"}, err))
            return 1;
        if (pos.size() < 2) {
            err << "Usage: modbox log <game> [--lines <n>] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        bool okLines = false;
        const int maxLines = optionValue(arguments, "--lines").toInt(&okLines);
        const QList<LoaderLogEntry> logs = LogReader::discoverLogs(game);
        if (logs.isEmpty()) {
            if (json)
                printJson(QJsonObject{{"ok", false}, {"gameId", game.id}, {"logs", QJsonArray()}});
            else
                out << "No mod loader log found for " << shown(game.title) << ".\n";
            return 1;
        }
        const LoaderLogSnippet snip = LogReader::readTail(logs.first(), okLines && maxLines > 0 ? maxLines : LogReader::defaultMaxLines);
        if (json) {
            QJsonArray all;
            for (const LoaderLogEntry &e : logs)
                all.append(QJsonObject{{"label", e.label}, {"path", e.path}, {"totalBytes", e.totalBytes}});
            printJson(QJsonObject{
                {"ok", snip.ok},
                {"gameId", game.id},
                {"label", snip.label},
                {"path", snip.path},
                {"truncated", snip.truncated},
                {"totalBytes", snip.totalBytes},
                {"text", snip.text},
                {"logs", all},
            });
        } else {
            out << "=== " << shown(snip.label) << " (" << snip.path << ") ===\n" << snip.text << "\n";
        }
        return snip.ok ? 0 : 1;
    }

    if (cmd == "doctor") {
        if (!rejectUnknownOptions(arguments, {"--json"}, {"--data-dir"}, err))
            return 1;
        QList<GameEntry> targets;
        if (pos.size() >= 2) {
            GameEntry game;
            if (!findGame(games, pos[1], &game, err))
                return 1;
            targets.append(game);
        } else {
            targets = games;
        }
        QJsonArray reports;
        int totalIssues = 0;
        for (const GameEntry &g : targets) {
            const GameModState st = deployer.loadState(g.id);
            const ProfileEntry *prof = st.findProfile(st.activeProfile);
            QStringList issues;
            if (!QDir(g.installPath).exists())
                issues << QStringLiteral("Game folder is missing: ") + g.installPath;
            if (!GameDiscovery::flatpakMaySee(g.flatpak, deployer.dataRoot()))
                issues << QStringLiteral("Flatpak launcher (%1) cannot read Modbox's folder.").arg(g.flatpak);
            if (prof && !prof->isVanilla) {
                for (const ModEntry &m : prof->mods) {
                    if (m.enabled && !QDir(m.stagingPath).exists())
                        issues << QStringLiteral("Staged files are missing for %1.").arg(shown(m.name));
                    if (m.enabled && !m.dependencies.isEmpty()) {
                        for (const ModEntry &other : prof->mods) {
                            if (other.enabled || other.id == m.id)
                                continue;
                            if (m.needs(other))
                                issues << QStringLiteral("%1 needs %2, which is turned off.").arg(shown(m.name), shown(other.name));
                        }
                    }
                }
            }
            // Check recorded deployed symlinks for broken targets.
            QFile recFile(deployer.deploymentRecordPath(g.id));
            if (recFile.open(QIODevice::ReadOnly)) {
                const QJsonObject rec = QJsonDocument::fromJson(recFile.readAll()).object();
                const QString folder = rec.value("installPath").toString(g.installPath);
                int brokenLinks = 0;
                for (const QJsonValue &v : rec.value("deployed").toArray()) {
                    const QFileInfo fi(folder + "/" + v.toString());
                    if (fi.isSymLink() && !fi.exists())
                        ++brokenLinks;
                }
                if (brokenLinks > 0)
                    issues << QStringLiteral("%1 deployed mod link(s) point to missing files.").arg(brokenLinks);
            }
            const ProtonReport pr = ProtonBridge::inspect(g, prof ? *prof : ProfileEntry{}, deployer.dataRoot());
            if (prof && !prof->isVanilla && !pr.effectiveOverrides.isEmpty() && !pr.prefixPatched && !pr.steamLaunchWired && !st.launchOptionSet) {
                issues << (pr.prefixExists
                               ? QStringLiteral("Proton overrides are not wired yet.")
                               : QStringLiteral("Proton prefix not created yet; start the game once first."));
            }
            if (prof && !prof->isVanilla && g.loaderType == "CreationEngine") {
                bool hasPlugin = false;
                for (const ModEntry &m : prof->mods) {
                    if (!m.enabled)
                        continue;
                    for (const QString &f : m.files) {
                        const QString lower = f.toLower();
                        if (lower.startsWith("data/") && !lower.mid(5).contains('/')
                            && (lower.endsWith(".esp") || lower.endsWith(".esm") || lower.endsWith(".esl"))) {
                            hasPlugin = true;
                        }
                    }
                }
                if (hasPlugin && (g.protonPrefix.isEmpty() || !QFileInfo::exists(g.protonPrefix + "/user.reg"))) {
                    issues << (g.isCustom && g.protonPrefix.isEmpty()
                                   ? QStringLiteral("The mods aren't turned on in %1 yet.").arg(shown(g.title))
                                   : QStringLiteral("The mods aren't turned on in %1 yet. Start the game once, quit it, then run modbox deploy.").arg(shown(g.title)));
                }
                // Check for missing master plugins in deployed Data/ files.
                const QDir dataDir(g.installPath + "/" + Deployer::resolveCaseInsensitivePath(g.installPath, "Data"));
                QSet<QString> present;
                for (const QString &name : dataDir.entryList({"*.esm", "*.esp", "*.esl"}, QDir::Files | QDir::System))
                    present.insert(name.toLower());
                for (const QString &name : dataDir.entryList({"*.esm", "*.esp", "*.esl"}, QDir::Files | QDir::System)) {
                    for (const QString &master : pluginMasters(dataDir.filePath(name))) {
                        if (!present.contains(master.toLower()))
                            issues << QStringLiteral("%1 needs %2, which is missing.").arg(shown(name), shown(master));
                    }
                }
            }
            if (st.needsDeploy())
                issues << QStringLiteral("Active pack has unapplied changes (run modbox deploy).");

            totalIssues += issues.size();
            reports.append(QJsonObject{
                {"gameId", g.id},
                {"title", g.title},
                {"ok", issues.isEmpty()},
                {"issues", QJsonArray::fromStringList(issues)},
            });
            if (!json && (!issues.isEmpty() || targets.size() == 1)) {
                out << shown(g.title) << " [" << g.id << "]: " << (issues.isEmpty() ? "OK\n" : "\n");
                for (const QString &issue : issues)
                    out << "  - " << issue << "\n";
            }
        }
        if (json)
            printJson(QJsonObject{{"ok", totalIssues == 0}, {"issueCount", totalIssues}, {"games", reports}});
        else if (totalIssues == 0 && targets.size() != 1)
            out << "All " << targets.size() << " games look healthy.\n";
        return totalIssues == 0 ? 0 : 1;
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
        // With --deploy this is one step: refused for a running game, the pack in use stays the chosen one.
        if (arguments.contains("--deploy") && Deployer::isRunning(game, &error)) {
            err << error << "\n";
            return 1;
        }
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
            if (Deployer::isRunning(game, &error)) {
                err << error << "\n";
                return 1;
            }
            if (!ProtonBridge::patchUserReg(report.userRegPath, game.id, report.effectiveOverrides, &error)) {
                err << error << "\n";
                return 1;
            }
            report = ProtonBridge::inspect(game, prof ? *prof : ProfileEntry{}, deployer.dataRoot());
        } else if (arguments.contains("--unpatch")) {
            if (Deployer::isRunning(game, &error)) {
                err << error << "\n";
                return 1;
            }
            if (report.prefixExists && !ProtonBridge::unpatchUserReg(report.userRegPath, game.id, &error, report.effectiveOverrides)) {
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
        if (json) {
            printJson(installed.toJson());
            return 0;
        }
        out << "Added " << shown(installed.name) << " (" << installed.files.size() << " files) to the pack " << prof << ".\n";
        QStringList picked;
        for (const QJsonValue &step : FomodInstaller::savedChoices(installed.stagingPath)) {
            for (const QJsonValue &group : step.toObject()) {
                for (const QJsonValue &option : group.toArray())
                    picked << shown(option.toString());
            }
        }
        if (!picked.isEmpty())
            out << "It comes with options. These are used: " << picked.join(", ") << ". To pick others, add it in the Modbox window.\n";
        out << "Run modbox deploy \"" << game.title << "\" to put it into the game.\n";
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

    if (cmd == "saves") {
        if (!rejectUnknownOptions(arguments, {"--json", "--backup"}, {"--restore", "--data-dir"}, err))
            return 1;
        if (pos.size() < 2 || (arguments.contains("--backup") && arguments.contains("--restore"))) {
            err << "Usage: modbox saves <game> [--backup | --restore <id>] [--json]\n";
            return 1;
        }
        GameEntry game;
        if (!findGame(games, pos[1], &game, err))
            return 1;
        const SaveGames saves(deployer.dataRoot() + "/saves");
        const QList<SaveFolder> folders = SaveGames::locate(game, paths.steamRoot);
        const QString pack = deployer.loadState(game.id).activeProfile;
        const QString packName = pack == "Vanilla" ? QString() : pack;
        const auto copyJson = [](const SaveBackup &b) {
            return QJsonObject{{"id", b.id}, {"when", b.when.toString(Qt::ISODate)}, {"pack", b.pack},
                               {"reason", b.reason}, {"files", b.files}, {"bytes", b.bytes}};
        };
        QString error;
        if (arguments.contains("--backup")) {
            SaveBackup made;
            const SaveGames::Result r = saves.backUp(game, paths.steamRoot, "hand", packName, &made, &error);
            const char *said = r == SaveGames::Result::Made        ? "made"
                               : r == SaveGames::Result::Unchanged ? "unchanged"
                               : r == SaveGames::Result::NothingFound ? "no-saves" : "failed";
            if (json) {
                QJsonObject o{{"ok", r != SaveGames::Result::Failed}, {"gameId", game.id}, {"result", said}};
                if (r == SaveGames::Result::Made)
                    o.insert("backup", copyJson(made));
                if (!error.isEmpty())
                    o.insert("error", error);
                printJson(o);
            } else if (r == SaveGames::Result::Made) {
                out << "Backed up " << made.files << " save files of " << shown(game.title) << " as " << made.id << "\n";
            } else if (r == SaveGames::Result::Unchanged) {
                out << "The saves of " << shown(game.title) << " have not changed since the last copy.\n";
            } else if (r == SaveGames::Result::NothingFound) {
                out << "No saves of " << shown(game.title) << " were found.\n";
            } else {
                err << error << "\n";
            }
            return r == SaveGames::Result::Failed || r == SaveGames::Result::NothingFound ? 1 : 0;
        }
        if (arguments.contains("--restore")) {
            const QString id = optionValue(arguments, "--restore");
            if (GameWatch::anyRunning(game)) {
                err << shown(game.title) << " is running. Close it first, or it may write over the saves.\n";
                return 1;
            }
            const bool ok = saves.restore(game, paths.steamRoot, id, packName, &error);
            if (json)
                printJson(QJsonObject{{"ok", ok}, {"gameId", game.id}, {"id", id}, {"error", error}});
            else if (ok)
                out << "Put back the saves of " << shown(game.title) << " from " << id << ". The ones from before are kept as a copy too.\n";
            else
                err << error << "\n";
            return ok ? 0 : 1;
        }
        const QList<SaveBackup> copies = saves.list(game.id);
        if (json) {
            QJsonArray f, c;
            for (const SaveFolder &x : folders)
                f.append(QJsonObject{{"key", x.key}, {"label", x.label}, {"path", x.path}});
            for (const SaveBackup &b : copies)
                c.append(copyJson(b));
            printJson(QJsonObject{{"ok", true}, {"gameId", game.id}, {"folders", f}, {"backups", c}});
            return 0;
        }
        if (folders.isEmpty())
            out << "No saves of " << shown(game.title) << " were found.\n";
        for (const SaveFolder &x : folders)
            out << x.label << ": " << x.path << "\n";
        for (const SaveBackup &b : copies)
            out << "  " << b.id << "  " << (b.pack.isEmpty() ? QStringLiteral("Original") : b.pack) << "  " << b.reason << "  " << b.files
                << " files, " << QLocale::c().formattedDataSize(b.bytes) << "\n";
        return 0;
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
        if (GameWatch::anyRunning(game)) {
            err << game.title << " is already running.\n";
            return 1;
        }
        const QString prof = packNamed(deployer.loadState(game.id), optionValue(arguments, "--profile", game.activeProfile));
        // As from the window: a copy of the saves first, when they changed since the last one.
        QString saveError;
        if (SaveGames(deployer.dataRoot() + "/saves").backUp(game, paths.steamRoot, "play", prof == "Vanilla" ? QString() : prof, nullptr, &saveError)
            == SaveGames::Result::Failed) {
            err << "Your saves were not backed up: " << saveError << "\n";
            return 1;
        }
        const DeployResult dep = deployer.deployProfile(game, prof, true);
        if (!dep.ok) {
            err << dep.message << "\n";
            return 1;
        }
        const Backend::Started started = Backend::startGame(game, prof, deployer);
        if (started == Backend::Started::NeedsSteam) {
            err << "Open Steam first.\n";
            return 1;
        }
        if (started == Backend::Started::No) {
            err << "No launch command configured for " << game.title << ". Set one in Modbox Share & Settings.\n";
            return 1;
        }
        out << "Launched " << game.title << " (" << prof << ")\n";
        return 0;
    }

    err << "Unknown command: " << cmd << "\nRun modbox --help to see them all.\n";
    return 1;
}
