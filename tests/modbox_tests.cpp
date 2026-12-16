#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "backend.h"
#include "configeditor.h"
#include "deployer.h"
#include "gamediscovery.h"
#include "packsync.h"
#include "protonbridge.h"
#include "storeclient.h"
#include "theme.h"
#include "translator.h"

namespace {

// The first bytes of a Windows program: enough for its 32/64-bit header.
QByteArray peHeader(quint16 machine) {
    QByteArray head(128, '\0');
    head.replace(0, 2, "MZ");
    head[60] = 64;
    head.replace(64, 4, QByteArray("PE\0\0", 4));
    head[68] = char(machine & 0xff);
    head[69] = char(machine >> 8);
    return head;
}

StorePackage package(const QString &fullName, const QStringList &dependencies = {}, int downloads = 0) {
    StorePackage p;
    p.fullName = fullName;
    p.name = fullName.section('-', 1);
    p.owner = fullName.section('-', 0, 0);
    p.latestVersion = "1.0.0";
    p.downloadUrl = "https://example.invalid/" + fullName;
    p.dependencies = dependencies;
    p.downloads = downloads;
    return p;
}

QStringList names(const QList<StorePackage> &packages) {
    QStringList out;
    for (const StorePackage &p : packages)
        out << p.fullName;
    return out;
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class ModboxTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void discoversSteamAndCustomRecompGames() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        QVERIFY(QDir().mkpath(steam + "/steamapps/common/PlateUp/PlateUp_Data"));
        QVERIFY(QDir().mkpath(steam + "/steamapps/compatdata/1599600/pfx"));
        QVERIFY(write(steam + "/steamapps/compatdata/1599600/pfx/user.reg", "WINE REGISTRY Version 2\n"));
        QVERIFY(write(steam + "/steamapps/libraryfolders.vdf",
                      "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + steam.toUtf8() + "\"\n\t}\n}\n"));
        QVERIFY(write(steam + "/steamapps/appmanifest_1599600.acf",
                      "\"AppState\"\n{\n\t\"appid\"\t\"1599600\"\n\t\"name\"\t\"PlateUp!\"\n\t\"installdir\"\t\"PlateUp\"\n}\n"));
        // Runtime entry should be filtered out.
        QVERIFY(QDir().mkpath(steam + "/steamapps/common/Proton - Experimental"));
        QVERIFY(write(steam + "/steamapps/appmanifest_1493710.acf",
                      "\"AppState\"\n{\n\t\"appid\"\t\"1493710\"\n\t\"name\"\t\"Proton Experimental\"\n\t\"installdir\"\t\"Proton - Experimental\"\n}\n"));

        const QString recompDir = dir.filePath("gta-sa-recomp");
        QVERIFY(QDir().mkpath(recompDir));
        GameEntry custom;
        custom.id = GameDiscovery::makeGameId("custom", "GTA San Andreas Recompiled");
        custom.title = "GTA San Andreas Recompiled";
        custom.source = "Recomp";
        custom.installPath = recompDir;
        custom.loaderType = "Recomp";
        custom.isCustom = true;

        DiscoveryPaths paths;
        paths.steamRoot = steam;
        paths.customGamesJson = dir.filePath("custom-games.json");
        QVERIFY(GameDiscovery::saveCustomGames(paths.customGamesJson, {custom}));

        const QList<GameEntry> games = GameDiscovery::discoverAll(paths);
        QCOMPARE(games.size(), 2);
        QCOMPARE(games[0].title, QString("GTA San Andreas Recompiled"));
        QCOMPARE(games[0].loaderType, QString("Recomp"));
        QCOMPARE(games[1].title, QString("PlateUp!"));
        QCOMPARE(games[1].loaderType, QString("BepInEx"));
        QVERIFY(games[1].thunderstoreSlug.isEmpty());
        QCOMPARE(games[1].nexusDomain, QString("plateup"));
        QVERIFY(games[1].isProton);
    }

    void stagesDeploysResolvesConflictsAndRestoresVanilla() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("game");
        QVERIFY(QDir().mkpath(gameDir + "/Data/Textures"));
        QVERIFY(write(gameDir + "/Data/Textures/hero.txt", "VANILLA_HERO"));

        GameEntry game;
        game.id = "custom-test";
        game.title = "Test Game";
        game.installPath = gameDir;
        game.loaderType = "Generic";

        const QString modA = dir.filePath("modA");
        // Lowercase "data/textures" tests Linux case-insensitive resolution!
        QVERIFY(write(modA + "/data/textures/hero.txt", "MOD_A_HERO"));
        QVERIFY(write(modA + "/extraA.txt", "EXTRA_A"));

        const QString modB = dir.filePath("modB");
        QVERIFY(write(modB + "/Data/Textures/hero.txt", "MOD_B_HERO"));

        Deployer deployer(dir.filePath("data"));
        ModEntry hintA;
        hintA.id = "mod-a";
        hintA.name = "Mod A";
        ModEntry hintB;
        hintB.id = "mod-b";
        hintB.name = "Mod B";

        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", modA, hintA, nullptr, &err), qPrintable(err));
        QVERIFY2(deployer.installFromPath(game, "Default", modB, hintB, nullptr, &err), qPrintable(err));

        // Conflict should be detected on both mods, and state should report unapplied changes.
        const GameModState st = deployer.loadState(game.id);
        QVERIFY(st.needsDeploy());
        const ProfileEntry *def = st.findProfile("Default");
        QVERIFY(def);
        QCOMPARE(def->mods.size(), 2);
        QVERIFY(!def->mods[0].conflicts.isEmpty());
        QVERIFY(!def->mods[1].conflicts.isEmpty());

        // Mod B was added second -> higher priority -> Mod B wins hero.txt.
        const DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok, qPrintable(res.message));
        QCOMPARE(res.backupsCreated, 1);
        QCOMPARE(res.conflictsResolved, 1);
        QVERIFY(!deployer.loadState(game.id).needsDeploy());

        QFile deployedHero(gameDir + "/Data/Textures/hero.txt");
        QVERIFY(deployedHero.open(QIODevice::ReadOnly));
        QCOMPARE(deployedHero.readAll(), QByteArray("MOD_B_HERO"));
        QVERIFY(QFileInfo::exists(gameDir + "/extraA.txt"));

        // Switching to Vanilla cleanly restores the original vanilla file and removes mod files.
        const DeployResult van = deployer.deployProfile(game, "Vanilla", false);
        QVERIFY(van.ok);
        QVERIFY(!QFileInfo::exists(gameDir + "/extraA.txt"));
        QFile restoredHero(gameDir + "/Data/Textures/hero.txt");
        QVERIFY(restoredHero.open(QIODevice::ReadOnly));
        QCOMPARE(restoredHero.readAll(), QByteArray("VANILLA_HERO"));
        QVERIFY(!QFileInfo(gameDir + "/Data/Textures/hero.txt").isSymLink());
    }

    void aDeployCutShortLeavesTheOriginalGame() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.title = "G";
        game.installPath = dir.filePath("game");
        game.loaderType = "Generic";
        const QString hero = game.installPath + "/Data/hero.txt";
        QVERIFY(write(hero, "original"));
        QVERIFY(write(game.installPath + "/Blocker", "a file where the second mod wants a folder"));
        QVERIFY(write(dir.filePath("a/Data/hero.txt"), "modded"));
        QVERIFY(write(dir.filePath("b/Blocker/x.txt"), "x"));

        const Deployer deployer(dir.filePath("data"));
        ModEntry a, b;
        a.id = "a";
        b.id = "b";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("b"), b));

        // It fails on the second mod, after the first one replaced a file.
        QVERIFY(!deployer.deployProfile(game, "Default").ok);
        QVERIFY(deployer.deployProfile(game, "Vanilla").ok);
        QCOMPARE(read(hero), QByteArray("original"));
        QVERIFY(!QFileInfo(hero).isSymLink());
        QCOMPARE(QDir(game.installPath).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList({"Blocker", "Data"}));

        // Power loss between setting the original aside and linking the mod.
        QVERIFY(deployer.removeMod("g", "Default", "b"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(hero), QByteArray("modded"));
        QVERIFY(QFile::remove(hero));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(hero), QByteArray("original"));

        // The same, left behind by a version that only wrote its record at the end.
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QVERIFY(QFile::remove(deployer.deploymentRecordPath("g")));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(hero), QByteArray("original"));
        QVERIFY(!QFileInfo::exists(deployer.backupRoot("g")));
    }

    void theGameIsLeftAloneWhenItsRecordCannotBeSaved() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(write(game.installPath + "/hero.txt", "original"));
        QVERIFY(write(dir.filePath("a/hero.txt"), "modded"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry a;
        a.id = "a";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(write(dir.filePath("data/deployments"), "a file where the folder goes"));
        const DeployResult res = deployer.deployProfile(game, "Default");
        QVERIFY(!res.ok);
        QVERIFY2(res.message.contains("left alone"), qPrintable(res.message));
        QCOMPARE(read(game.installPath + "/hero.txt"), QByteArray("original"));
        QVERIFY(!QFileInfo(game.installPath + "/hero.txt").isSymLink());
    }

    void gameUpdatesAndTheUsersOwnLinksSurviveUndeploying() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(write(game.installPath + "/engine.dll", "version 1"));
        QVERIFY(write(dir.filePath("elsewhere/save.cfg"), "the user's"));
        QVERIFY(QFile::link(dir.filePath("elsewhere/save.cfg"), game.installPath + "/save.cfg"));
        QVERIFY(QFile::link("/unplugged/old.cfg", game.installPath + "/old.cfg"));
        QVERIFY(QDir().mkpath(game.installPath + "/Mods")); // the game ships it empty
        for (const char *name : {"engine.dll", "save.cfg", "old.cfg", "Mods/One/new.txt"})
            QVERIFY(write(dir.filePath(QString("a/") + name), "modded"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry a;
        a.id = "a";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(game.installPath + "/save.cfg"), QByteArray("modded"));

        // Steam replaces the link with the updated file.
        QVERIFY(QFile::remove(game.installPath + "/engine.dll"));
        QVERIFY(write(game.installPath + "/engine.dll", "version 2"));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(game.installPath + "/engine.dll"), QByteArray("version 2"));
        QCOMPARE(QFileInfo(game.installPath + "/save.cfg").symLinkTarget(), dir.filePath("elsewhere/save.cfg"));
        QCOMPARE(read(dir.filePath("elsewhere/save.cfg")), QByteArray("the user's"));
        QCOMPARE(QFileInfo(game.installPath + "/old.cfg").symLinkTarget(), QString("/unplugged/old.cfg"));
        QVERIFY(QDir(game.installPath + "/Mods").exists());
        QVERIFY(QDir(game.installPath + "/Mods").isEmpty());

        // An unplugged game drive keeps its record and backups for when it is back.
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QVERIFY(QDir().rename(game.installPath, dir.filePath("unplugged")));
        QVERIFY(!deployer.undeploy(game).ok);
        QVERIFY(!QFileInfo::exists(game.installPath));
        QVERIFY(QDir().rename(dir.filePath("unplugged"), game.installPath));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(game.installPath + "/engine.dll"), QByteArray("version 2"));
    }

    void aGameThatCannotBeRestoredYetKeepsItsRecord() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        const QString data = game.installPath + "/Data";
        QVERIFY(write(data + "/hero.txt", "original"));
        QVERIFY(write(dir.filePath("a/Data/hero.txt"), "modded"));
        QVERIFY(write(dir.filePath("a/Data/new.txt"), "new"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry a;
        a.id = "a";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(deployer.deployProfile(game, "Default").ok);

        // A folder Modbox may not write to: nothing is forgotten, and a later try finishes the job.
        QVERIFY(QFile::setPermissions(data, QFile::ReadOwner | QFile::ExeOwner));
        const DeployResult res = deployer.undeploy(game);
        QVERIFY(QFile::setPermissions(data, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(!res.ok);
        QVERIFY(QFileInfo::exists(deployer.deploymentRecordPath("g")));
        QCOMPARE(read(deployer.backupRoot("g") + "/Data/hero.txt"), QByteArray("original"));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(QDir(data).entryList(QDir::Files | QDir::System), QStringList{"hero.txt"});
        QCOMPARE(read(data + "/hero.txt"), QByteArray("original"));

        // Another Modbox is busy with this game.
        const int other = ::open(qPrintable(deployer.stateFilePath("g") + ".lock"), O_RDWR);
        QCOMPARE(::flock(other, LOCK_EX | LOCK_NB), 0);
        QVERIFY(!deployer.deployProfile(game, "Default").ok);
        QVERIFY(!QFileInfo(data + "/hero.txt").isSymLink());
        ::close(other);
        QVERIFY(deployer.deployProfile(game, "Default").ok);
    }

    void tidyingUpEndsWhenFoldersVanishMeanwhile() {
        QTemporaryDir dir;
        const QString game = dir.filePath("game");
        QVERIFY(QDir().mkpath(game + "/New"));
        QVERIFY(write(game + "/Kept/file.txt", "x"));
        // Steam removed New/a/b just now. This used to spin forever, so it gets its own thread.
        QThread *worker = QThread::create([game] {
            Deployer::removeEmptyParents(game + "/New/a/b/mod.txt", game);
            Deployer::removeEmptyParents(game + "/Kept/gone/mod.txt", game);
            Deployer::removeEmptyParents(game + "/mod.txt", game);
        });
        worker->start();
        QVERIFY(worker->wait(5000)); // a stuck thread can't be ended, so a failure leaves it behind
        delete worker;
        QCOMPARE(QDir(game).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"Kept"});
        QVERIFY(QFileInfo::exists(game + "/Kept/file.txt"));
    }

    void modsShareOneSpellingOfAFolder() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(QDir().mkpath(game.installPath));
        QVERIFY(write(dir.filePath("a/Mods/One/a.txt"), "a"));
        QVERIFY(write(dir.filePath("b/mods/one/b.txt"), "b"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry a, b;
        a.id = "a";
        b.id = "b";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("b"), b));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(QDir(game.installPath).entryList(QDir::Dirs | QDir::NoDotAndDotDot), QStringList{"Mods"});
        QCOMPARE(QDir(game.installPath + "/Mods/One").entryList(QDir::Files), QStringList({"a.txt", "b.txt"}));
    }

    void profilesKeepTheirOwnVersionOfAMod() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(QDir().mkpath(game.installPath));
        const QString deployed = game.installPath + "/mod.txt";
        for (const char *version : {"1.0.0", "2.0.0"})
            QVERIFY(write(dir.filePath(QString(version) + "/mod.txt"), version));
        const Deployer deployer(dir.filePath("data"));
        const auto install = [&](const QString &profile, const QString &version) {
            ModEntry hint;
            hint.id = "Me-Mod";
            hint.version = version;
            return deployer.installFromPath(game, profile, dir.filePath(version), hint);
        };
        QVERIFY(install("Default", "1.0.0"));
        QVERIFY(deployer.createProfile("g", "Friend"));
        QVERIFY(install("Friend", "2.0.0"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(deployed), QByteArray("1.0.0"));
        QVERIFY(deployer.deployProfile(game, "Friend").ok);
        QCOMPARE(read(deployed), QByteArray("2.0.0"));

        // A broken download leaves the installed copy working.
        QVERIFY(write(dir.filePath("broken.zip"), "not a zip"));
        ModEntry hint;
        hint.id = "Me-Mod";
        hint.version = "2.0.0";
        QVERIFY(!deployer.installFromPath(game, "Friend", dir.filePath("broken.zip"), hint));
        QCOMPARE(read(deployed), QByteArray("2.0.0"));

        // Files go once no profile wants them and the game no longer links to them.
        const auto staged = [&] { return QDir(deployer.stagingRoot("g")).entryList(QDir::Dirs | QDir::NoDotAndDotDot); };
        QCOMPARE(staged().size(), 2);
        QVERIFY(deployer.removeMod("g", "Friend", "Me-Mod"));
        QCOMPARE(read(deployed), QByteArray("2.0.0"));
        QVERIFY(deployer.deployProfile(game, "Friend").ok);
        QVERIFY(!QFileInfo(deployed).isSymLink());
        QCOMPARE(staged(), QStringList{"Me-Mod@1.0.0"});

        // Mods staged before versions had their own folder keep working and are tidied up on upgrade.
        GameModState state = deployer.loadState("g");
        QVERIFY(QDir().rename(deployer.stagingRoot("g") + "/Me-Mod@1.0.0", deployer.stagingRoot("g") + "/Me-Mod"));
        state.findProfile("Default")->mods[0].stagingPath = deployer.stagingRoot("g") + "/Me-Mod";
        QVERIFY(deployer.saveState(state));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(deployed), QByteArray("1.0.0"));
        QVERIFY(install("Default", "2.0.0"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(deployed), QByteArray("2.0.0"));
        QCOMPARE(staged(), QStringList{"Me-Mod@2.0.0"});
    }

    void archivesCannotBringLinks() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("private/key"), "secret"));
        QVERIFY(write(dir.filePath("mod/real.txt"), "x"));
        QVERIFY(write(dir.filePath("mod/.hidden/real.txt"), "x"));
        QVERIFY(QFile::link(dir.filePath("private/key"), dir.filePath("mod/.hidden/key")));
        QVERIFY(QFile::link(dir.filePath("private"), dir.filePath("mod/.folder")));
        QVERIFY(QFile::link("real.txt", dir.filePath("mod/inside.txt")));
        QCOMPARE(QProcess::execute("mkfifo", {dir.filePath("mod/pipe")}), 0);
        QCOMPARE(QProcess::execute("bsdtar", {"-acf", dir.filePath("evil.tar.gz"), "-C", dir.filePath("mod"), "."}), 0);

        QString err;
        QVERIFY2(Deployer::extractArchive(dir.filePath("evil.tar.gz"), dir.filePath("out"), &err), qPrintable(err));
        QStringList found;
        QDirIterator it(dir.filePath("out"), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden,
                        QDirIterator::Subdirectories);
        while (it.hasNext())
            found << QDir(dir.filePath("out")).relativeFilePath(it.next());
        found.sort();
        QCOMPARE(found, QStringList({".hidden", ".hidden/real.txt", "real.txt"}));
        QCOMPARE(read(dir.filePath("private/key")), QByteArray("secret"));
    }

    void dllOverridesCannotCarryCommands() {
        QCOMPARE(ProtonBridge::normalizeOverride(" DInput8.dll "), QString("dinput8=n,b"));
        QCOMPARE(ProtonBridge::normalizeOverride("*d3d9 = native, builtin"), QString("*d3d9=n,b"));
        QCOMPARE(ProtonBridge::normalizeOverride("xinput1_3=b"), QString("xinput1_3=b"));
        const QStringList hostile{
            "x=n,b\" ; touch /tmp/owned ; \"", "$(touch owned)=n,b", "`touch owned`", "x=$(touch owned)", "x=n,b;y=n",
            "x\"=\"native\"\n[Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Run]\n\"y=n", "x\ny=n,b", "../evil=n", "x=", "=n,b",
            "two words=n",
        };
        for (const QString &text : hostile)
            QVERIFY2(ProtonBridge::normalizeOverride(text).isEmpty(), qPrintable(text));

        // Everything they used to reach: the registry, the launch option and the wrapper script.
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.title = QString("Game\ntouch '%1'\n").arg(dir.filePath("owned"));
        game.protonPrefix = dir.filePath("pfx");
        ProfileEntry profile;
        profile.name = "Friend";
        profile.dllOverrides = hostile;
        profile.dllOverrides << "version=n,b" << QString("x=n,b\"; touch '%1'; \"").arg(dir.filePath("owned"));
        const QString userReg = game.protonPrefix + "/user.reg";
        QVERIFY(write(userReg, "WINE REGISTRY Version 2\n"));
        const ProtonReport report = ProtonBridge::inspect(game, profile, dir.filePath("state"), dir.filePath("userdata"));
        QCOMPARE(report.effectiveOverrides, QStringList{"version=n,b"});
        QCOMPARE(report.steamLaunchOption, QString("WINEDLLOVERRIDES=\"version=n,b\" %command%"));
        QVERIFY(ProtonBridge::patchUserReg(userReg, game.id, profile.dllOverrides));
        QVERIFY(!read(userReg).contains("Microsoft"));
        QVERIFY(ProtonBridge::writeLaunchWrapper(report.wrapperScriptPath, game, profile.dllOverrides));
        QCOMPARE(QProcess::execute(report.wrapperScriptPath, {"true"}), 0);
        QVERIFY(!QFileInfo::exists(dir.filePath("owned")));
    }

    void gamesSharingAPrefixKeepTheirOwnOverrides() {
        QTemporaryDir dir;
        const QString userReg = dir.filePath("pfx/user.reg");
        const QByteArray before = "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\DllOverrides] 1\n\"winhttp\"=\"builtin\"\n";
        QVERIFY(write(userReg, before));
        QVERIFY(ProtonBridge::patchUserReg(userReg, "one", {"winhttp=n,b"}));
        QVERIFY(ProtonBridge::patchUserReg(userReg, "two", {"winhttp=n,b", "version=n,b"}));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b", "version=n,b"}));
        QVERIFY(ProtonBridge::patchUserReg(userReg, "three", {"dwmapi=n,b"}));

        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "two"));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b", "dwmapi=n,b"}));
        QVERIFY(!read(userReg).contains("version"));
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "three"));
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "one"));
        QCOMPARE(read(userReg), before);
        QVERIFY(!QFileInfo::exists(dir.filePath("pfx/modbox-overrides.json")));

        // The first records had no games in them. They still revert, and gain their game on the next deploy.
        const QByteArray wired = QByteArray(before).replace("\"builtin\"", "\"native,builtin\"");
        const QByteArray flat = "{\"winhttp\": {\"set\": \"\\\"native,builtin\\\"\", \"previous\": \"\\\"builtin\\\"\"}}";
        QVERIFY(write(userReg, wired));
        QVERIFY(write(dir.filePath("pfx/modbox-overrides.json"), flat));
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "one"));
        QCOMPARE(read(userReg), before);
        QVERIFY(write(userReg, wired));
        QVERIFY(write(dir.filePath("pfx/modbox-overrides.json"), flat));
        QVERIFY(ProtonBridge::patchUserReg(userReg, "one", {"winhttp=n,b"}));
        QCOMPARE(read(userReg), wired);
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "one"));
        QCOMPARE(read(userReg), before);
    }

    void removingOrTurningOffAModLeavesNoDeadLinks() {
        QTemporaryDir dir;
        const QString game = dir.filePath("game");
        QVERIFY(write(game + "/hero.txt", "original"));
        QVERIFY(write(dir.filePath("a/hero.txt"), "modded"));
        QVERIFY(write(dir.filePath("a/Extra/x.txt"), "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", ""));
        const auto deadLinks = [&] {
            int dead = 0;
            QDirIterator it(game, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QFileInfo fi(it.next());
                dead += fi.isSymLink() && !fi.exists();
            }
            return dead;
        };
        backend.installLocalMod(dir.filePath("a"));
        QCOMPARE(read(game + "/hero.txt"), QByteArray("modded"));
        const QString id = backend.mods().first().toMap().value("id").toString();

        backend.toggleMod(id);
        QCOMPARE(backend.statusMessage(), QString("Turned off a"));
        QCOMPARE(read(game + "/hero.txt"), QByteArray("original"));
        QCOMPARE(deadLinks(), 0);
        backend.toggleMod(id);

        // Removing it while its files are deployed, with the deploy that follows failing.
        QVERIFY(QFile::rename(game, game + "-away"));
        backend.removeMod(id);
        QVERIFY(backend.statusError());
        QVERIFY(QFile::rename(game + "-away", game));
        QCOMPARE(deadLinks(), 0);
        backend.deployActiveProfile();
        QCOMPARE(read(game + "/hero.txt"), QByteArray("original"));
        QVERIFY(!QFileInfo::exists(game + "/Extra"));
        QVERIFY(QDir(dir.filePath("data/staging/custom-alpha")).isEmpty());

        // An override that isn't one is refused instead of silently dropped.
        backend.addManualDllOverride("x\"; rm -rf ~");
        QVERIFY(backend.statusError());
        backend.addManualDllOverride("DInput8.dll");
        QVERIFY(!backend.statusError());
        QVERIFY(backend.protonReport().value("effectiveOverrides").toStringList().contains("dinput8=n,b"));
    }

    void routesUnrealPakModsToTildeMods() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("Palworld");
        QVERIFY(QDir().mkpath(gameDir + "/Engine"));
        QVERIFY(QDir().mkpath(gameDir + "/Pal/Content/Paks"));

        GameEntry game;
        game.id = "steam-1623730";
        game.title = "Palworld";
        game.installPath = gameDir;
        game.loaderType = GameDiscovery::detectLoaderType(gameDir, "Palworld");
        QCOMPARE(game.loaderType, QString("UnrealPak"));

        const QString pakFile = dir.filePath("CoolSkin_P.pak");
        QVERIFY(write(pakFile, "FAKE_PAK_BYTES"));

        Deployer deployer(dir.filePath("data"));
        ModEntry installed;
        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", pakFile, ModEntry{}, &installed, &err), qPrintable(err));
        QCOMPARE(installed.installKind, QString("unreal_pak"));
        QVERIFY(installed.files.contains("Pal/Content/Paks/~mods/CoolSkin_P/CoolSkin_P.pak"));
    }

    void protonBridgeDetectsAndPatchesAtomically() {
        QTemporaryDir dir;
        const QString pfx = dir.filePath("pfx");
        const QString userReg = pfx + "/user.reg";
        QVERIFY(write(userReg,
                      "WINE REGISTRY Version 2\n\n"
                      "[Software\\\\Wine\\\\DllOverrides] 1700000000\n"
                      "\"existing\"=\"native\"\n"));

        GameEntry game;
        game.id = "steam-1599600";
        game.title = "PlateUp!";
        game.appId = "1599600";
        game.protonPrefix = pfx;
        game.isProton = true;
        game.loaderType = "BepInEx";

        ProfileEntry prof;
        prof.name = "Default";
        ModEntry m;
        m.id = "BepInExPack";
        m.enabled = true;
        m.files = {"winhttp.dll", "BepInEx/core/BepInEx.dll"};
        prof.mods.append(m);

        const ProtonReport before = ProtonBridge::inspect(game, prof, dir.filePath("state"));
        QVERIFY(before.prefixExists);
        QVERIFY(!before.prefixPatched);
        QVERIFY(before.effectiveOverrides.contains("winhttp=n,b"));
        QCOMPARE(before.steamLaunchOption, QString("WINEDLLOVERRIDES=\"winhttp=n,b\" %command%"));

        QString err;
        QVERIFY2(ProtonBridge::patchUserReg(userReg, game.id, before.effectiveOverrides, &err), qPrintable(err));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, before.effectiveOverrides));

        // Existing unrelated user keys must survive untouched.
        QFile f(userReg);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString patched = QString::fromUtf8(f.readAll());
        QVERIFY(patched.contains("\"existing\"=\"native\""));
        QVERIFY(patched.contains("\"winhttp\"=\"native,builtin\""));
        f.close();

        QVERIFY2(ProtonBridge::unpatchUserReg(userReg, game.id, &err), qPrintable(err));
        QVERIFY(!ProtonBridge::isUserRegPatched(userReg, before.effectiveOverrides));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString reverted = QString::fromUtf8(f.readAll());
        QVERIFY(reverted.contains("\"existing\"=\"native\""));
        QVERIFY(!reverted.contains("\"winhttp\"=\"native,builtin\""));
    }

    void storeClientParsesAndResolvesRecursiveDependencies() {
        const QByteArray sample =
            "["
            "{\"name\":\"BepInExPack\",\"full_name\":\"denikson-BepInExPack\",\"owner\":\"denikson\","
            "\"rating_score\":500,\"is_deprecated\":false,\"versions\":[{\"version_number\":\"5.4.2100\","
            "\"description\":\"Loader\",\"dependencies\":[],\"download_url\":\"https://thunderstore.io/dl/bepinex.zip\",\"downloads\":100000}]},"
            "{\"name\":\"CoreLib\",\"full_name\":\"dev-CoreLib\",\"owner\":\"dev\","
            "\"rating_score\":90,\"is_deprecated\":false,\"versions\":[{\"version_number\":\"1.2.0\","
            "\"description\":\"Library\",\"dependencies\":[\"denikson-BepInExPack-5.4.2100\"],\"download_url\":\"https://thunderstore.io/dl/corelib.zip\",\"downloads\":25000}]},"
            "{\"name\":\"AwesomeMod\",\"full_name\":\"auxxed-AwesomeMod\",\"owner\":\"auxxed\","
            "\"rating_score\":42,\"is_deprecated\":false,\"versions\":[{\"version_number\":\"2.0.0\","
            "\"description\":\"Fun gameplay mod\",\"dependencies\":[\"dev-CoreLib-1.2.0\"],\"download_url\":\"https://thunderstore.io/dl/awesome.zip\",\"downloads\":5000}]}"
            "]";

        const QList<StorePackage> catalog = StoreClient::parseThunderstoreCatalog(sample);
        QCOMPARE(catalog.size(), 3);

        const QList<StorePackage> chain = StoreClient::resolveDependencies(catalog, "auxxed-AwesomeMod");
        QCOMPARE(chain.size(), 3);
        QCOMPARE(chain[0].fullName, QString("denikson-BepInExPack"));
        QCOMPARE(chain[1].fullName, QString("dev-CoreLib"));
        QCOMPARE(chain[2].fullName, QString("auxxed-AwesomeMod"));

        // Verify dependency-graph loader detection automatically finds the core loader.
        const QList<StorePackage> coreLoaders = StoreClient::detectCoreLoaderPackages(catalog);
        QVERIFY(!coreLoaders.isEmpty());
        QCOMPARE(coreLoaders[0].fullName, QString("denikson-BepInExPack"));

        // Verify 503 "No cache available" is classified cleanly and mod managers are filtered out.
        QVERIFY(StoreClient::isUnavailableCommunityError(503, "{\"error\": \"No cache available\"}"));
        QVERIFY(StoreClient::isUnavailableCommunityError(404, ""));
        QVERIFY(!StoreClient::isUnavailableCommunityError(200, "[]"));

        QList<StorePackage> withMgr = catalog;
        StorePackage mgr;
        mgr.fullName = "ebkr-r2modman";
        mgr.name = "r2modman";
        mgr.downloads = 9999999;
        withMgr.append(mgr);
        const QList<StorePackage> filtered = StoreClient::filterAndSort(withMgr, "", "downloads");
        QCOMPARE(filtered.size(), 3);

        QString nextLink;
        const QByteArray commJson =
            "{\"pagination\":{\"next_link\":\"https://thunderstore.io/next\"},"
            "\"results\":[{\"identifier\":\"palworld\",\"name\":\"Palworld\"}]}";
        const QList<ThunderstoreCommunity> comms = StoreClient::parseThunderstoreCommunities(commJson, &nextLink);
        QCOMPARE(comms.size(), 1);
        QCOMPARE(comms[0].identifier, QString("palworld"));
        QCOMPARE(nextLink, QString("https://thunderstore.io/next"));
    }

    void registryOverridesSurviveWineRewritingTheFile() {
        QTemporaryDir dir;
        const QString userReg = dir.filePath("pfx/user.reg");
        const QByteArray before = "WINE REGISTRY Version 2\n\n"
                                  "[Software\\\\Wine\\\\DllOverrides] 1700000000\n#time=1dd\n"
                                  "\"existing\"=\"native\"\n\"winhttp\"=\"builtin\"\n\n"
                                  "[Software\\\\Wine\\\\Other] 1\n\"name\"=\"caf\xe9\"\n";
        QVERIFY(write(userReg, before));
        auto contents = [&] {
            QFile f(userReg);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };

        const QStringList wanted{"winhttp=n,b", "dwmapi=n,b"};
        QVERIFY(ProtonBridge::patchUserReg(userReg, "g", wanted));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, wanted));
        QVERIFY(!contents().contains(";"));
        QVERIFY(!contents().contains("\"winhttp\"=\"builtin\""));

        // Wine drops comments and sorts keys; the overrides still count as wired.
        QByteArray rewritten = contents();
        rewritten.replace("#time=1dd\n", "#time=2ee\n\"aaa\"=\"native\"\n");
        QVERIFY(write(userReg, rewritten));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, wanted));
        QVERIFY(ProtonBridge::patchUserReg(userReg, "g", wanted));
        QCOMPARE(contents().count("\"winhttp\""), 1);

        // Reverting restores the user's own value, byte for byte elsewhere.
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "g"));
        QByteArray expected = before;
        expected.replace("#time=1dd\n", "#time=2ee\n\"aaa\"=\"native\"\n");
        QCOMPARE(contents(), expected);
    }

    void findsTheFolderAndBuildAUnityGameRunsFrom() {
        QTemporaryDir dir;
        const QString nested = dir.filePath("PlateUp");
        QVERIFY(write(nested + "/PlateUp/PlateUp.exe", peHeader(0x8664)));
        QVERIFY(write(nested + "/PlateUp/PlateUp_Data/Managed/Assembly-CSharp.dll", "x"));
        QVERIFY(write(nested + "/Redist/vcredist.exe", "x"));
        QCOMPARE(GameDiscovery::resolveGameRoot(nested), nested + "/PlateUp");
        QCOMPARE(GameDiscovery::resolveGameRoot(nested + "/PlateUp"), nested + "/PlateUp");
        const UnityBuild mono = GameDiscovery::inspectUnity(nested + "/PlateUp");
        QVERIFY(mono.isUnity && !mono.il2cpp && !mono.is32Bit && !mono.nativeLinux);
        QVERIFY(StoreClient::bepInExFor(mono).downloadUrl.endsWith("BepInEx_win_x64_5.4.23.6.zip"));

        const QString old = dir.filePath("old");
        QVERIFY(write(old + "/Old.exe", peHeader(0x014c)));
        QVERIFY(write(old + "/Old_Data/mainData", "x"));
        QVERIFY(StoreClient::bepInExFor(GameDiscovery::inspectUnity(old)).downloadUrl.endsWith("BepInEx_win_x86_5.4.23.6.zip"));

        const QString il2cpp = dir.filePath("il2cpp");
        QVERIFY(write(il2cpp + "/Game.exe", peHeader(0x8664)));
        QVERIFY(write(il2cpp + "/GameAssembly.dll", "x"));
        QVERIFY(write(il2cpp + "/Game_Data/il2cpp_data/x", "x"));
        QCOMPARE(StoreClient::bepInExFor(GameDiscovery::inspectUnity(il2cpp)).fullName, QString("BepInEx-BepInExPack_IL2CPP"));

        // A Linux build can still be called .exe, and Windows loaders do nothing in it.
        const QString native = dir.filePath("native");
        QVERIFY(write(native + "/Game.exe", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(write(native + "/Game_Data/x", "x"));
        QVERIFY(GameDiscovery::inspectUnity(native).nativeLinux);
        QVERIFY(StoreClient::bepInExFor(GameDiscovery::inspectUnity(native)).fullName.isEmpty());

        // An Unreal game without an exe on top is already the right folder.
        QVERIFY(QDir().mkpath(dir.filePath("ue/ProjectX/Content/Paks")));
        QVERIFY(write(dir.filePath("ue/steam/helper.exe"), "x"));
        QCOMPARE(GameDiscovery::resolveGameRoot(dir.filePath("ue")), dir.filePath("ue"));

        // Two folders with programs: no way to tell, so the path stays.
        QVERIFY(write(dir.filePath("two/a/a.exe"), "x"));
        QVERIFY(write(dir.filePath("two/b/b.exe"), "x"));
        QCOMPARE(GameDiscovery::resolveGameRoot(dir.filePath("two")), dir.filePath("two"));
    }

    void picksOneLoaderPerCommunity() {
        // Helpers named after the loader and the abandoned pack must not come along.
        StorePackage oldPack = package("BepInEx-BepInExPack_Silksong", {}, 900);
        oldPack.deprecated = true;
        QCOMPARE(names(StoreClient::detectCoreLoaderPackages(
                     {oldPack, package("silksong_modding-BepInExPack_Silksong", {}, 10),
                      package("j-BepInExConfigurationManager", {"BepInEx-BepInExPack_Silksong-1.0.0"}, 800),
                      package("a-Mod", {"silksong_modding-BepInExPack_Silksong-1.0.0", "j-BepInExConfigurationManager-1.0.0"})})),
                 QStringList{"silksong_modding-BepInExPack_Silksong"});
        QCOMPARE(names(StoreClient::detectCoreLoaderPackages(
                     {package("Steamodded-Steamodded"), package("Thunderstore-lovely"),
                      package("a-Joker", {"Thunderstore-lovely-1.0.0", "Steamodded-Steamodded-1.0.0"})})),
                 (QStringList{"Thunderstore-lovely", "Steamodded-Steamodded"}));
        // Recomps load mods themselves: a popular text library is not a loader.
        QVERIFY(StoreClient::detectCoreLoaderPackages({package("x-Text_API"), package("a-Mod", {"x-Text_API-1.0.0"})}).isEmpty());
        QVERIFY(StoreClient::isSupportedLoader(StoreClient::loaderFamily("LavaGang-MelonLoader")));
        QVERIFY(!StoreClient::isSupportedLoader(StoreClient::loaderFamily("NotNet-GDWeave")));
        QVERIFY(!StoreClient::isSupportedLoader(StoreClient::loaderFamily("northstar-Northstar")));
        QCOMPARE(StoreClient::loaderFamily("ifBars-S1API_Forked"), QString());

        // Thunderstore has no 32-bit MelonLoader; a 32-bit game ignores the 64-bit one.
        UnityBuild unity;
        unity.isUnity = true;
        const StorePackage melon = StoreClient::melonLoaderFor(unity);
        QCOMPARE(melon.fullName, QString("LavaGang-MelonLoader"));
        QVERIFY(melon.downloadUrl.startsWith("https://thunderstore.io/package/download/LavaGang/MelonLoader/"));
        unity.is32Bit = true;
        QVERIFY(StoreClient::installable(melon, unity).downloadUrl.endsWith("/v0.7.3/MelonLoader.x86.zip"));
        unity.nativeLinux = true;
        QVERIFY(StoreClient::melonLoaderFor(unity).fullName.isEmpty());

        const StorePackage ue4ss = StoreClient::installable(package("Thunderstore-unreal_shimloader"));
        QCOMPARE(ue4ss.fullName, QString("Thunderstore-unreal_shimloader"));
        QVERIFY(ue4ss.downloadUrl.startsWith("https://github.com/UE4SS-RE/RE-UE4SS/releases/"));
    }

    void putsLoaderFilesWhereGamesLoadThem() {
        QTemporaryDir dir;
        Deployer deployer(dir.filePath("data"));
        auto deployed = [&](const GameEntry &game, const QString &id) {
            ModEntry hint, installed;
            hint.id = id;
            QString err;
            if (!deployer.installFromPath(game, "Default", dir.filePath(id), hint, &installed, &err))
                qWarning() << err;
            return installed.files;
        };

        GameEntry unity;
        unity.id = "unity";
        unity.installPath = dir.filePath("unity");
        unity.loaderType = "BepInEx";
        QVERIFY(QDir().mkpath(unity.installPath));
        QVERIFY(write(dir.filePath("BepInEx-BepInExPack/winhttp.dll"), "x"));
        QVERIFY(write(dir.filePath("BepInEx-BepInExPack/doorstop_config.ini"), "x"));
        QVERIFY(write(dir.filePath("BepInEx-BepInExPack/BepInEx/core/BepInEx.dll"), "x"));
        QCOMPARE(deployed(unity, "BepInEx-BepInExPack"),
                 (QStringList{"BepInEx/core/BepInEx.dll", "doorstop_config.ini", "winhttp.dll"}));

        GameEntry unreal;
        unreal.id = "unreal";
        unreal.installPath = dir.filePath("unreal");
        unreal.loaderType = "UnrealPak";
        QVERIFY(QDir().mkpath(unreal.installPath + "/Pal/Content/Paks"));
        QVERIFY(QDir().mkpath(unreal.installPath + "/Pal/Binaries/Win64"));
        QVERIFY(write(dir.filePath("ue4ss/dwmapi.dll"), "x"));
        QVERIFY(write(dir.filePath("ue4ss/ue4ss/UE4SS.dll"), "x"));
        QVERIFY(write(dir.filePath("ue4ss/ue4ss/Mods/Keybinds/Scripts/main.lua"), "x"));
        QCOMPARE(deployed(unreal, "ue4ss"),
                 (QStringList{"Pal/Binaries/Win64/dwmapi.dll", "Pal/Binaries/Win64/ue4ss/Mods/Keybinds/Scripts/main.lua",
                              "Pal/Binaries/Win64/ue4ss/UE4SS.dll"}));
        QVERIFY(write(dir.filePath("a-PalPod/mod/enabled.txt"), ""));
        QVERIFY(write(dir.filePath("a-PalPod/mod/scripts/main.lua"), "x"));
        QVERIFY(write(dir.filePath("a-PalPod/pak/PalPod.pak"), "x"));
        QVERIFY(write(dir.filePath("a-PalPod/Sources/x.uasset"), "x"));
        QCOMPARE(deployed(unreal, "a-PalPod"),
                 (QStringList{"Pal/Binaries/Win64/ue4ss/Mods/a-PalPod/enabled.txt",
                              "Pal/Binaries/Win64/ue4ss/Mods/a-PalPod/scripts/main.lua",
                              "Pal/Content/Paks/LogicMods/a-PalPod/PalPod.pak"}));

        GameEntry witcher;
        witcher.id = "witcher";
        witcher.installPath = dir.filePath("witcher");
        witcher.loaderType = "REDengine";
        QVERIFY(QDir().mkpath(witcher.installPath + "/content"));
        QVERIFY(write(dir.filePath("w/modFriendlyHUD/content/blob0.bundle"), "x"));
        QCOMPARE(deployed(witcher, "w"), QStringList{"mods/modFriendlyHUD/content/blob0.bundle"});
    }

    void putsMelonLoaderModsWhereItLoadsThem() {
        QTemporaryDir dir;
        Deployer deployer(dir.filePath("data"));
        GameEntry game;
        game.loaderType = "MelonLoader";
        auto deployed = [&](const QString &slug, const QString &id, const QStringList &files) {
            game.id = "game-" + slug;
            game.thunderstoreSlug = slug;
            game.installPath = dir.filePath("game-" + slug);
            if (!QDir().mkpath(game.installPath))
                return QStringList{"no folder"};
            const QString source = dir.filePath(slug + "/" + id);
            for (const QString &f : files) {
                if (!write(source + "/" + f, "x"))
                    return QStringList{"no file"};
            }
            ModEntry hint, installed;
            hint.id = id;
            QString err;
            if (!deployer.installFromPath(game, "Default", source, hint, &installed, &err))
                qWarning() << err;
            installed.files.sort();
            return installed.files;
        };

        // The loader itself goes next to the exe, without its package files.
        QCOMPARE(deployed("schedule-i", "LavaGang-MelonLoader",
                          {"version.dll", "NOTICE.txt", "manifest.json", "README.md", "MelonLoader/net6/MelonLoader.dll"}),
                 (QStringList{"MelonLoader/net6/MelonLoader.dll", "version.dll"}));

        // MelonLoader 0.7 skips a mod's folder without its manifest.json, and reads Plugins and
        // UserLibs inside it by their exact names.
        QCOMPARE(deployed("schedule-i", "a-Mod", {"manifest.json", "icon.png", "README.md", "Mods/a.dll", "plugins/b.dll", "UserData/c/d.json"}),
                 (QStringList{"Mods/a-Mod/Mods/a.dll", "Mods/a-Mod/Plugins/b.dll", "Mods/a-Mod/manifest.json", "UserData/a-Mod/c/d.json"}));
        QCOMPARE(deployed("schedule-i", "a-Flat", {"manifest.json", "Flat.dll"}),
                 (QStringList{"Mods/a-Flat/Flat.dll", "Mods/a-Flat/manifest.json"}));

        // A download without a manifest has to go straight into the folders.
        QCOMPARE(deployed("schedule-i", "loose", {"Loose.dll"}), QStringList{"Mods/Loose.dll"});
        QCOMPARE(deployed("schedule-i", "wrapped", {"Wrapped v1/Mods/w.dll", "Wrapped v1/UserLibs/lib.dll"}),
                 (QStringList{"Mods/w.dll", "UserLibs/lib.dll"}));

        // Communities from before MelonLoader 0.7 share one set of folders.
        QCOMPARE(deployed("bonelab", "NEP-Hitmarkers",
                          {"manifest.json", "For BONELAB/Mods/Hit.dll", "For BONELAB/UserData/Not Enough Photons/Hitmarkers/s.wav"}),
                 (QStringList{"Mods/Hit.dll", "UserData/Not Enough Photons/Hitmarkers/s.wav"}));
        QCOMPARE(deployed("bonelab", "b-Loose", {"manifest.json", "Field.dll", "Helper.plugin.dll", "Shared.lib.dll", "Cat.body"}),
                 (QStringList{"Mods/Field.dll", "Plugins/Helper.plugin.dll", "UserData/PlayerModels/Cat.body", "UserLibs/Shared.lib.dll"}));
        QCOMPARE(deployed("rumble", "r-Map", {"manifest.json", "Map.dll", "maps/arena.json"}),
                 (QStringList{"Mods/Map.dll", "UserData/ModManager/r-Map/maps/arena.json"}));

        QCOMPARE(ProtonBridge::detectDllOverridesFromFiles({"MelonLoader/net6/MelonLoader.dll", "version.dll"}, "MelonLoader"),
                 QStringList{"version=n,b"});
    }

    void matchesGamesToTheirCommunity() {
        QTemporaryDir dir;
        auto entry = [&](const QString &title, const QString &steamId, bool unityGame = true) {
            GameEntry g;
            g.title = title;
            g.appId = steamId;
            g.installPath = dir.filePath(title);
            if (unityGame) {
                write(g.installPath + "/Game.exe", peHeader(0x8664));
                write(g.installPath + "/UnityPlayer.dll", "x");
                write(g.installPath + "/Game_Data/globalgamemanagers", "x");
            } else {
                QDir().mkpath(g.installPath);
            }
            GameDiscovery::enrichMetadata(&g);
            return g;
        };
        // The Steam ID finds it whatever the store calls it, and brings the loader its mods need.
        const GameEntry schedule = entry("Schedule I Early Access", "3164500");
        QCOMPARE(schedule.thunderstoreSlug, QString("schedule-i"));
        QCOMPARE(schedule.loaderType, QString("MelonLoader"));
        QVERIFY(schedule.modsAvailable);
        // Outside Steam the title has to do.
        QCOMPARE(entry("Schedule I", "").thunderstoreSlug, QString("schedule-i"));
        QCOMPARE(entry("PEAK", "3527290").loaderType, QString("BepInEx"));
        // Same title, other Steam game: no match.
        QCOMPARE(entry("Peak", "999999999").thunderstoreSlug, QString());
        // The hand-written table still decides for the games it has.
        const GameEntry balatro = entry("Balatro", "2379780", false);
        QCOMPARE(balatro.loaderType, QString("Lovely"));
        QCOMPARE(balatro.nexusDomain, QString("balatro"));
        // Files never overrule an engine the community's loader can't run in.
        QCOMPARE(GameDiscovery::loaderTypeFor("UnrealPak", "schedule-i"), QString("UnrealPak"));
        QCOMPARE(GameDiscovery::loaderTypeFor("BepInEx", "lethal-company"), QString("BepInEx"));
    }

    void keepsModLoadersOutOfAntiCheatGames() {
        QTemporaryDir dir;
        auto entry = [&](const QString &title, const QString &file) {
            GameEntry g;
            g.title = title;
            g.installPath = dir.filePath(title);
            write(g.installPath + "/Game.exe", peHeader(0x8664));
            write(g.installPath + "/Game_Data/globalgamemanagers", "x");
            write(g.installPath + "/" + file, "x");
            GameDiscovery::enrichMetadata(&g);
            return g;
        };
        for (const QString file : {"EasyAntiCheat/Settings.json", "start_protected_game.exe", "Game/Binaries/Win64/BattlEye/BEClient.dll"}) {
            const GameEntry g = entry("Arena " + QString::number(qHash(file)), file);
            QVERIFY2(g.hasAntiCheat && g.modsBlocked && !g.modsAvailable, qPrintable(file));
            QCOMPARE(g.modHubLabel, QString("Online / Anti-cheat"));
        }
        // A community for the game means people mod it offline: allowed, with a warning.
        const GameEntry known = entry("Lethal Company", "EasyAntiCheat/Settings.json");
        QVERIFY(known.hasAntiCheat && !known.modsBlocked && known.modsAvailable);
        const GameEntry plain = entry("Plain", "readme.txt");
        QVERIFY(!plain.hasAntiCheat && !plain.modsBlocked);

        // Adding it by hand with a loader and a page doesn't get around it.
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(write(dir.filePath("Shooter/BattlEye/BEService_x64.exe"), "x"));
        QVERIFY(backend.addCustomGame("Shooter", dir.filePath("Shooter"), "BepInEx", "lethal-company", "", ""));
        backend.runOneClickSetup();
        QVERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().contains("anti-cheat"), qPrintable(backend.statusMessage()));
        backend.clearStatus();
        backend.installStorePackage("a-Mod");
        QVERIFY2(backend.statusMessage().contains("anti-cheat"), qPrintable(backend.statusMessage()));

        // Nor does dropping a file, and mods from before the anti-cheat was known come out again.
        QVERIFY(write(dir.filePath("cheat/mod.dll"), "x"));
        backend.clearStatus();
        backend.handleDroppedUrls({QUrl::fromLocalFile(dir.filePath("cheat"))});
        QVERIFY2(backend.statusMessage().contains("anti-cheat"), qPrintable(backend.statusMessage()));
        Deployer deployer(dir.filePath("data"));
        GameEntry shooter;
        shooter.id = "shooter";
        shooter.title = "Shooter";
        shooter.loaderType = "Generic";
        shooter.installPath = dir.filePath("Shooter");
        QString error;
        QVERIFY2(deployer.installFromPath(shooter, "Default", dir.filePath("cheat"), ModEntry{}, nullptr, &error), qPrintable(error));
        QVERIFY(deployer.deployProfile(shooter, "Default", true).ok);
        QVERIFY(QFileInfo(shooter.installPath + "/mod.dll").isSymLink());
        shooter.modsBlocked = true;
        QVERIFY(!deployer.installFromPath(shooter, "Default", dir.filePath("cheat"), ModEntry{}, nullptr, &error));
        const DeployResult refused = deployer.deployProfile(shooter, "Default", true);
        QVERIFY(!refused.ok && refused.message.contains("anti-cheat"));
        QVERIFY(!QFileInfo(shooter.installPath + "/mod.dll").isSymLink());
        QVERIFY(deployer.deployProfile(shooter, "Vanilla", true).ok);
    }

    void findsThePrefixLutrisFallsBackTo() {
        QTemporaryDir dir;
        const QString home = dir.filePath("home");
        auto prefix = [&](const QString &path) { return write(path + "/user.reg", "x") && QDir().mkpath(path + "/drive_c"); };
        const QString exe = home + "/Games/thing/prefix/drive_c/Thing/thing.exe";
        QVERIFY(write(exe, "x"));
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "", home), QString());

        const QString shared = home + "/Games/umu/umu-default";
        QVERIFY(prefix(shared));
        QVERIFY(prefix(home + "/.wine"));
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "", home), shared);
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "ge-proton", home), shared);
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "GE-Proton10-4", home), shared);
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "lutris-GE-Proton8-26-x86_64", home), home + "/.wine");
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "system", home), home + "/.wine");

        // A prefix around or next to the exe wins.
        QVERIFY(prefix(home + "/Games/thing/prefix"));
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(exe, "", home), home + "/Games/thing/prefix");
        QVERIFY(write(home + "/Games/other/bin/other.exe", "x"));
        QVERIFY(prefix(home + "/Games/other/pfx"));
        QCOMPARE(GameDiscovery::lutrisDefaultPrefix(home + "/Games/other/bin/other.exe", "", home), home + "/Games/other/pfx");
    }

    // Serves files for the downloads and Thunderstore's cached catalog, so setup runs end to end offline.
    void oneClickSetupOnlyReportsWhatHappened() {
        QTemporaryDir dir;
        const QString games = dir.filePath("games");
        for (const QString name : {"Alpha", "Beta", "Zulu"}) {
            QVERIFY(write(games + "/" + name + "/" + name + ".exe", peHeader(0x8664)));
            QVERIFY(write(games + "/" + name + "/" + name + "_Data/Managed/x.dll", "x"));
        }
        const QString pack = dir.filePath("pack");
        QVERIFY(write(pack + "/BepInExPack/winhttp.dll", "x"));
        QVERIFY(write(pack + "/BepInExPack/BepInEx/core/BepInEx.dll", "x"));
        QCOMPARE(QProcess::execute("bsdtar", {"-acf", dir.filePath("pack.zip"), "-C", pack, "BepInExPack"}), 0);
        QFile zip(dir.filePath("pack.zip"));
        QVERIFY(zip.open(QIODevice::ReadOnly));
        const QByteArray zipBytes = zip.readAll();

        // A web server that answers /ok with the pack and everything else with 404, after a moment.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &zipBytes] {
                const bool ok = socket->readAll().startsWith("GET /ok");
                const QByteArray body = ok ? zipBytes : QByteArray("no");
                QTimer::singleShot(200, socket, [socket, ok, body] {
                    socket->write(QByteArray("HTTP/1.1 ") + (ok ? "200 OK" : "404 Not Found") + "\r\nContent-Length: "
                                  + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            });
        });
        auto catalog = [&](const QString &slug, const QByteArray &path) {
            return write(dir.filePath("data/cache/thunderstore-" + slug + ".json"),
                         "[{\"name\":\"BepInExPack\",\"full_name\":\"BepInEx-BepInExPack\",\"owner\":\"BepInEx\",\"versions\":"
                         "[{\"version_number\":\"5.4.1\",\"dependencies\":[],\"download_url\":\"http://127.0.0.1:"
                             + QByteArray::number(server.serverPort()) + path + "\"}]}]");
        };
        QVERIFY(catalog("good", "/ok"));
        QVERIFY(catalog("bad", "/missing"));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", games + "/Alpha", "BepInEx", "", "alpha", ""));
        QVERIFY(backend.addCustomGame("Beta", games + "/Beta", "BepInEx", "bad", "beta", ""));
        QVERIFY(backend.addCustomGame("Zulu", games + "/Zulu", "BepInEx", "good", "zulu", ""));

        // Switching games while the loader downloads: it still goes to the game it was meant for.
        backend.selectGameById("custom-zulu");
        QVERIFY(!backend.modSetupReady());
        backend.runOneClickSetup();
        QVERIFY(backend.busy());
        backend.selectGameById("custom-alpha");
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.selectedGameId(), QString("custom-alpha"));
        QVERIFY(!backend.modSetupReady());
        QVERIFY(QFileInfo::exists(games + "/Zulu/winhttp.dll"));
        QVERIFY(!QFileInfo::exists(games + "/Alpha/winhttp.dll"));
        // No Proton prefix here, so it must say so instead of claiming the mods will load.
        QVERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().contains("Proton prefix"), qPrintable(backend.statusMessage()));
        backend.selectGameById("custom-zulu");
        QVERIFY(backend.modSetupReady());

        // A failed download stays a failure and leaves the setup button there to retry.
        backend.selectGameById("custom-beta");
        backend.runOneClickSetup();
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().startsWith("Download failed"), qPrintable(backend.statusMessage()));
        QVERIFY(!backend.modSetupReady());

        // Playing the original game takes every mod file out; setup still counts as done.
        backend.selectGameById("custom-zulu");
        backend.launchOriginalGame();
        QCOMPARE(backend.activeProfile(), QString("Vanilla"));
        QVERIFY(!QFileInfo::exists(games + "/Zulu/winhttp.dll"));
        QVERIFY(backend.modSetupReady());

        // And there is a way back: Play with Mods returns to the profile that was left.
        QCOMPARE(backend.moddedProfile(), QString("Default"));
        backend.launchWithMods();
        QCOMPARE(backend.activeProfile(), QString("Default"));
        QCOMPARE(backend.moddedProfile(), QString());
        QVERIFY(QFileInfo::exists(games + "/Zulu/winhttp.dll"));

        // Removing the loader brings the button back.
        QVERIFY(backend.modSetupReady());
        backend.removeMod("BepInEx-BepInExPack");
        QVERIFY(!backend.modSetupReady());
    }

    void importedPacksCannotReachOutsideThemselves() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("private/key"), "secret"));
        QVERIFY(write(dir.filePath("pack/modbox-pack.json"),
                      "{\"profile\":\"Evil\",\"mods\":[{\"id\":\"../../../../../../../.." + dir.filePath("private").toUtf8()
                          + "\",\"name\":\"x\"}]}"));
        QVERIFY(QDir().mkpath(dir.filePath("pack/staged")));
        QCOMPARE(QProcess::execute("bsdtar", {"-acf", dir.filePath("evil.modbox.zip"), "-C", dir.filePath("pack"), "."}), 0);

        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(QDir().mkpath(game.installPath));
        Deployer deployer(dir.filePath("data"));
        QString summary, err;
        QVERIFY(PackSync::importUniversalBundle(game, "", dir.filePath("evil.modbox.zip"), deployer, &summary, &err));
        QVERIFY(deployer.loadState("g").findProfile("Evil")->mods.isEmpty());
        QVERIFY(QDir(deployer.stagingRoot("g")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }

    void getModsOnlyShowsTheSelectedGame() {
        // Nothing here may reach the network; a closed port keeps a forced refresh waiting or failing.
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", 1));
        const auto restoreProxy = qScopeGuard([] { QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy); });

        QTemporaryDir dir;
        const auto catalog = [&](const QByteArray &slug, const QByteArray &mod) {
            return write(dir.filePath("data/cache/thunderstore-" + slug + ".json"),
                         "[{\"name\":\"" + mod + "\",\"full_name\":\"Me-" + mod + "\",\"owner\":\"Me\",\"versions\":"
                         "[{\"version_number\":\"1.0.0\",\"dependencies\":[],\"download_url\":\"http://127.0.0.1:1/x\"}]}]");
        };
        QVERIFY(catalog("alpha", "AlphaMod"));
        QVERIFY(catalog("other-game", "OtherMod"));
        QVERIFY(write(dir.filePath("data/cache/thunderstore-communities.json"),
                      "[{\"identifier\":\"other-game\",\"name\":\"Other Game\"}]"));
        for (const char *name : {"Alpha", "Beta", "Gamma"})
            QVERIFY(QDir().mkpath(dir.filePath(QString("games/") + name)));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("games/Alpha"), "BepInEx", "alpha", "", ""));
        QVERIFY(backend.addCustomGame("Beta", dir.filePath("games/Beta"), "BepInEx", "beta", "", ""));
        QVERIFY(backend.addCustomGame("Gamma", dir.filePath("games/Gamma"), "BepInEx", "", "gamma", ""));
        backend.loadThunderstoreCommunities();
        const auto shown = [&] {
            QStringList names;
            for (const QVariant &pkg : backend.storePackages())
                names << pkg.toMap().value("name").toString();
            return names;
        };

        // The game search box moves the selection too, so the mods and the mod search go with it.
        backend.selectGameById("custom-alpha");
        backend.refreshStore(false);
        QCOMPARE(shown(), QStringList{"AlphaMod"});
        backend.setStoreQuery("alpha");
        backend.setGameFilter("Gamma");
        QCOMPARE(backend.selectedGameId(), QString("custom-gamma"));
        QCOMPARE(shown(), QStringList());
        QCOMPARE(backend.storeQuery(), QString());
        backend.setGameFilter("");

        // Leaving a game whose list is still on its way must not leave the next one loading forever.
        backend.selectGameById("custom-beta");
        backend.refreshStore(true);
        QVERIFY(backend.storeLoading());
        backend.selectGameById("custom-alpha");
        QVERIFY(!backend.storeLoading());

        // Saving the settings untouched is not a link; a typed one is named and can be undone.
        backend.updateGameSettings("alpha", "", "BepInEx", "");
        QCOMPARE(backend.linkedCommunity(), QString());
        backend.selectGameById("custom-gamma");
        backend.updateGameSettings("other-game", "gamma", "BepInEx", "");
        QCOMPARE(backend.selectedGameId(), QString("custom-gamma"));
        QCOMPARE(backend.linkedCommunity(), QString("Other Game"));
        backend.refreshStore(false);
        QCOMPARE(shown(), QStringList{"OtherMod"});
        backend.unlinkThunderstore();
        QCOMPARE(backend.selectedGameId(), QString("custom-gamma"));
        QCOMPARE(backend.linkedCommunity(), QString());
        QCOMPARE(shown(), QStringList());
        QCOMPARE(backend.currentGame().value("thunderstoreSlug").toString(), QString());
        QCOMPARE(backend.currentGame().value("nexusDomain").toString(), QString("gamma"));
    }

    void setupLeavesUnsupportedGamesAlone() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Online");
        QVERIFY(write(game + "/Online.exe", peHeader(0x8664)));
        QVERIFY(write(game + "/Online_Data/Managed/x.dll", "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Online", game, "BepInEx", "", "", ""));
        QVERIFY(!backend.currentGame().value("modsAvailable").toBool());
        backend.runOneClickSetup();
        QVERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QCOMPARE(QDir(game).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 2);
    }

    void configEditorParsesAndSavesPreservingComments() {
        QTemporaryDir dir;
        const QString cfg = dir.filePath("BepInEx.cfg");
        QVERIFY(write(cfg,
                      "## Settings file\n"
                      "[Logging.Console]\n"
                      "## Enables console window\n"
                      "# Setting type: Boolean\n"
                      "# Default value: false\n"
                      "Enabled = false\n"
                      "MaxLines = 100\n"));

        const QList<ConfigField> fields = ConfigEditor::parseConfigFile(cfg);
        QCOMPARE(fields.size(), 2);
        QCOMPARE(fields[0].section, QString("Logging.Console"));
        QCOMPARE(fields[0].key, QString("Enabled"));
        QCOMPARE(fields[0].valueType, QString("bool"));
        QCOMPARE(fields[1].key, QString("MaxLines"));
        QCOMPARE(fields[1].valueType, QString("number"));

        QString err;
        QVERIFY2(ConfigEditor::updateConfigValue(cfg, "Logging.Console", "Enabled", "true", &err), qPrintable(err));
        const QList<ConfigField> updated = ConfigEditor::parseConfigFile(cfg);
        QCOMPARE(updated[0].value, QString("true"));

        QFile f(cfg);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(f.readAll()).contains("## Enables console window"));
    }

    void packSyncRoundTripsUniversalBundleR2ModmanAndLanShare() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("recomp-game");
        QVERIFY(QDir().mkpath(gameDir));

        GameEntry game;
        game.id = "custom-recomp";
        game.title = "GTA SA Recomp";
        game.installPath = gameDir;
        game.loaderType = "Recomp";

        const QString localMod = dir.filePath("hd-hud");
        QVERIFY(write(localMod + "/hud.bin", "HD_HUD_PAYLOAD"));

        Deployer deployer(dir.filePath("data"));
        ModEntry hint;
        hint.id = "auxxed-HDHud";
        hint.author = "auxxed";
        hint.name = "HDHud";
        hint.version = "1.2.3";
        QVERIFY(deployer.installFromPath(game, "Default", localMod, hint));

        const GameModState st = deployer.loadState(game.id);
        const ProfileEntry *def = st.findProfile("Default");
        QVERIFY(def);

        // 1. r2modman / Gale base64 archive round-trip
        QString err;
        const QByteArray r2Payload = PackSync::encodeR2ModmanPayload(*def, &err);
        QVERIFY2(r2Payload.startsWith("#r2modman\n"), qPrintable(err));
        R2ProfileImport decoded;
        QVERIFY2(PackSync::decodeR2ModmanPayload(r2Payload, dir.filePath("r2-out"), &decoded, &err), qPrintable(err));
        QCOMPARE(decoded.profileName, QString("Default"));
        QVERIFY(decoded.modStrings.contains("auxxed-HDHud-1.2.3"));

        // 2. Universal .modbox.zip export + LAN share + import into a brand-new profile
        const QString zipPath = dir.filePath("friend-pack.modbox.zip");
        QVERIFY2(PackSync::exportUniversalBundleZip(game, *def, deployer, zipPath, &err), qPrintable(err));
        QVERIFY(QFileInfo::exists(zipPath));

        PackSync sync;
        QString lanUrl;
        QVERIFY2(sync.startLanShare(zipPath, &lanUrl, &err), qPrintable(err));
        QVERIFY(sync.isLanSharing());

        // Download from the live ephemeral LAN server over HTTP.
        QNetworkAccessManager nam;
        QNetworkReply *reply = nam.get(QNetworkRequest(QUrl(lanUrl)));
        QEventLoop loop;
        connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        QCOMPARE(reply->error(), QNetworkReply::NoError);
        const QByteArray fetched = reply->readAll();
        reply->deleteLater();
        QVERIFY(fetched.size() > 50);
        sync.stopLanShare();

        const QString pulledPath = dir.filePath("pulled.modbox.zip");
        QVERIFY(write(pulledPath, fetched));
        QString summary;
        QVERIFY2(PackSync::importUniversalBundle(game, "FriendPack", pulledPath, deployer, &summary, &err), qPrintable(err));
        const GameModState after = deployer.loadState(game.id);
        const ProfileEntry *friendProf = after.findProfile("FriendPack");
        QVERIFY(friendProf);
        QCOMPARE(friendProf->mods.size(), 1);
        QCOMPARE(friendProf->mods[0].name, QString("HDHud"));
    }

    void commandsNeverGuessBetweenGames() {
        QTemporaryDir dir;
        QList<GameEntry> games;
        for (const QString &name : {QStringLiteral("Portal"), QStringLiteral("Portal 2"), QStringLiteral("Portal Stories"), QStringLiteral("Hades")}) {
            GameEntry g;
            g.title = name;
            g.id = "custom-" + QString(name).toLower().replace(' ', '-');
            g.source = "Custom";
            g.installPath = dir.filePath(name);
            QDir().mkpath(g.installPath);
            games << g;
        }
        QVERIFY(GameDiscovery::saveCustomGames(dir.filePath(".local/share/modbox/custom-games.json"), games));
        auto run = [&](const QString &query) {
            QProcess proc;
            proc.setProcessEnvironment([&] {
                QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
                env.insert("HOME", dir.path());
                env.remove("XDG_DATA_HOME");
                return env;
            }());
            proc.start(MODBOX_BINARY, {"profiles", query, "--json", "--data-dir", dir.filePath("data")});
            if (!proc.waitForFinished(10000) || proc.exitCode() != 0)
                return "error: " + QString::fromUtf8(proc.readAllStandardError());
            return QJsonDocument::fromJson(proc.readAllStandardOutput()).object().value("gameId").toString();
        };
        QCOMPARE(run("portal"), "custom-portal");            // an exact title beats the longer ones
        QCOMPARE(run("had"), "custom-hades");                // a part that fits one game
        QVERIFY(run("port").contains("custom-portal-2"));    // a part that fits several lists them
        QVERIFY(run("port").startsWith("error: "));
        QVERIFY(run("custom-portal-").startsWith("error: ")); // an old ID is not a part of a title
        QVERIFY(run("").startsWith("error: "));
    }

    void onlyTheUserCanReadTheNexusKey() {
        QTemporaryDir dir;
        DiscoveryPaths paths;
        Backend backend(paths, dir.filePath("data"));
        backend.setNexusApiKey("secret");
        const QFileInfo file(dir.filePath("data/settings.json"));
        QVERIFY(file.exists());
        QVERIFY(!(file.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)));
    }

    void cliRunsHeadlessWithJson() {
        QTemporaryDir dir;
        QProcess proc;
        proc.start(MODBOX_BINARY, {"--version"});
        QVERIFY(proc.waitForFinished(5000));
        QCOMPARE(proc.exitCode(), 0);
        QVERIFY(proc.readAllStandardOutput().contains("modbox "));

        proc.start(MODBOX_BINARY, {"status", "--json", "--data-dir", dir.filePath("data")});
        QVERIFY(proc.waitForFinished(10000));
        QCOMPARE(proc.exitCode(), 0);
        const QJsonObject obj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QVERIFY(obj.contains("gameCount"));
        QVERIFY(obj.contains("games"));
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", "{\"Save\": \"Guardar\", \"Open\": \"Abrir\"}"));
        QVERIFY(write(dir.path() + "/pt-BR.json", "{\"Save\": \"Salvar\"}"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void englishCatalogListsEveryString() {
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("demo-game");
        QVERIFY(QDir().mkpath(gameDir));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Demo Recomp", gameDir, "Recomp", "demo", "demo", ""));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *title = item(window->contentItem(), "gameTitle");
        QVERIFY(title);
        QCOMPARE(title->property("text").toString(), QString("Demo Recomp"));

        // Verify accent button text contrast matches theme.accentForeground.
        auto *deployBtn = item(window->contentItem(), "deployButton");
        QVERIFY(deployBtn);
        QCOMPARE(deployBtn->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        // Keyboard shortcuts: switch tabs 1..3 and open/close help overlay.
        QTest::keyClick(window, Qt::Key_2);
        QCOMPARE(window->property("mode").toInt(), 1);
        QTest::keyClick(window, Qt::Key_3);
        QCOMPARE(window->property("mode").toInt(), 2);
        QTest::keyClick(window, Qt::Key_1);
        QCOMPARE(window->property("mode").toInt(), 0);

        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(ModboxTests)
#include "modbox_tests.moc"
