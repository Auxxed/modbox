#include <QDir>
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
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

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

bool write(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int createTestZip(const QString &destZip, const QString &cwd, const QString &target) {
    const QString tool = !QStandardPaths::findExecutable("bsdtar").isEmpty() ? QStringLiteral("bsdtar") : QStringLiteral("tar");
    return QProcess::execute(tool, {"-acf", destZip, "-C", cwd, target});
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

QMap<QString, QJsonValue> readCatalog(const QString &path) {
    QMap<QString, QJsonValue> map;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return map;
    const QJsonObject obj = QJsonDocument::fromJson(file.readAll()).object();
    for (auto it = obj.begin(); it != obj.end(); ++it)
        map.insert(it.key(), it.value());
    return map;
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
        deployedHero.close();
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
        QVERIFY2(ProtonBridge::patchUserReg(userReg, before.effectiveOverrides, &err), qPrintable(err));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, before.effectiveOverrides));

        // Existing unrelated user keys must survive untouched.
        QFile f(userReg);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString patched = QString::fromUtf8(f.readAll());
        QVERIFY(patched.contains("\"existing\"=\"native\""));
        QVERIFY(patched.contains("\"winhttp\"=\"native,builtin\""));
        f.close();

        QVERIFY2(ProtonBridge::unpatchUserReg(userReg, &err), qPrintable(err));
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

        // Verify Nexus v2 GraphQL catalog parsing works without needing an API key.
        const QByteArray nexusGql =
            "{\"data\":{\"mods\":{\"nodes\":[{\"modId\":87,\"name\":\"VST_Core\",\"summary\":\"Core mod\","
            "\"version\":\"4.0.2\",\"author\":\"Tachbek\",\"endorsements\":332,\"downloads\":20393,"
            "\"updatedAt\":\"2026-10-28T21:29:16Z\"}]}}}";
        const QList<StorePackage> nexusPkgs = StoreClient::parseNexusGraphQLCatalog(nexusGql, "vampiresurvivors");
        QCOMPARE(nexusPkgs.size(), 1);
        QCOMPARE(nexusPkgs[0].fullName, QString("nexus-vampiresurvivors-87"));
        QCOMPARE(nexusPkgs[0].name, QString("VST_Core"));
        QCOMPARE(nexusPkgs[0].downloads, 20393);
        QCOMPARE(nexusPkgs[0].packageUrl, QString("https://www.nexusmods.com/vampiresurvivors/mods/87"));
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
        QVERIFY(ProtonBridge::patchUserReg(userReg, wanted));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, wanted));
        QVERIFY(!contents().contains(";"));
        QVERIFY(!contents().contains("\"winhttp\"=\"builtin\""));

        // Wine drops comments and sorts keys; the overrides still count as wired.
        QByteArray rewritten = contents();
        rewritten.replace("#time=1dd\n", "#time=2ee\n\"aaa\"=\"native\"\n");
        QVERIFY(write(userReg, rewritten));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, wanted));
        QVERIFY(ProtonBridge::patchUserReg(userReg, wanted));
        QCOMPARE(contents().count("\"winhttp\""), 1);

        // Reverting restores the user's own value, byte for byte elsewhere.
        QVERIFY(ProtonBridge::unpatchUserReg(userReg));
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

        // Native Linux Unity builds (even named .exe, like Vampire Survivors) get official native Linux BepInEx.
        const QString nativeMono = dir.filePath("native-mono");
        QVERIFY(write(nativeMono + "/Game.x86_64", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(write(nativeMono + "/Game_Data/x", "x"));
        const UnityBuild nMono = GameDiscovery::inspectUnity(nativeMono);
        QVERIFY(nMono.isUnity && nMono.nativeLinux && !nMono.il2cpp && !nMono.is32Bit);
        QCOMPARE(nMono.executableName, QString("Game.x86_64"));
        QVERIFY(StoreClient::bepInExFor(nMono).downloadUrl.endsWith("BepInEx_linux_x64_5.4.23.6.zip"));

        const QString nativeIl2cpp = dir.filePath("native-il2cpp");
        QVERIFY(write(nativeIl2cpp + "/VampireSurvivors.exe", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(write(nativeIl2cpp + "/GameAssembly.so", "x"));
        QVERIFY(write(nativeIl2cpp + "/VampireSurvivors_Data/il2cpp_data/x", "x"));
        const UnityBuild nIl2cpp = GameDiscovery::inspectUnity(nativeIl2cpp);
        QVERIFY(nIl2cpp.isUnity && nIl2cpp.nativeLinux && nIl2cpp.il2cpp && !nIl2cpp.is32Bit);
        QCOMPARE(nIl2cpp.executableName, QString("VampireSurvivors.exe"));
        QCOMPARE(StoreClient::bepInExFor(nIl2cpp).fullName, QString("BepInEx-BepInExPack_IL2CPP_Linux"));

        // 32-bit IL2CPP has no BepInEx build.
        const QString nativeIl2cpp32 = dir.filePath("native-il2cpp-32");
        QVERIFY(write(nativeIl2cpp32 + "/Old.x86", QByteArray("\x7f" "ELF\x01", 5)));
        QVERIFY(write(nativeIl2cpp32 + "/GameAssembly.so", "x"));
        QVERIFY(write(nativeIl2cpp32 + "/Old_Data/il2cpp_data/x", "x"));
        QVERIFY(StoreClient::bepInExFor(GameDiscovery::inspectUnity(nativeIl2cpp32)).fullName.isEmpty());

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
        QVERIFY(!StoreClient::isSupportedLoader(StoreClient::loaderFamily("LavaGang-MelonLoader")));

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
        QCOMPARE(createTestZip(dir.filePath("pack.zip"), pack, "BepInExPack"), 0);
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

        // Removing the loader brings the button back.
        backend.selectProfile("Default");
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
        QCOMPARE(createTestZip(dir.filePath("evil.modbox.zip"), dir.filePath("pack"), "."), 0);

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

    void staleCatalogErrorDoesNotWipeSelectedGame() {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", 1));
        const auto restoreProxy = qScopeGuard([] { QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy); });

        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"AlphaMod\",\"full_name\":\"Me-AlphaMod\",\"owner\":\"Me\",\"versions\":"
                      "[{\"version_number\":\"1.0.0\",\"dependencies\":[],\"download_url\":\"http://127.0.0.1:1/x\"}]}]"));
        QVERIFY(QDir().mkpath(dir.filePath("games/Alpha")));
        QVERIFY(QDir().mkpath(dir.filePath("games/Beta")));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("games/Alpha"), "BepInEx", "alpha", "", ""));
        QVERIFY(backend.addCustomGame("Beta", dir.filePath("games/Beta"), "BepInEx", "beta", "", ""));

        // Start a network fetch for Beta (which will fail asynchronously via the closed proxy),
        // then immediately switch to Alpha and display its cached catalog.
        backend.selectGameById("custom-beta");
        backend.refreshStore(true);
        backend.selectGameById("custom-alpha");
        backend.refreshStore(false);
        QCOMPARE(backend.storePackages().size(), 1);

        // Drain the event loop so Beta's catalogError fires; Alpha's catalog must remain intact.
        QTest::qWait(250);
        QCOMPARE(backend.selectedGameId(), QString("custom-alpha"));
        QCOMPARE(backend.storePackages().size(), 1);
        QCOMPARE(backend.storePackages().first().toMap().value("name").toString(), QString("AlphaMod"));
        QVERIFY(!backend.storeUnavailable());
        QVERIFY(!backend.storeLoading());
    }

    void r2ModmanImportDownloadsModsRestoresConfigsAndHonorsEnabledFlags() {
        QTemporaryDir dir;
        const QString alphaDir = dir.filePath("games/Alpha");
        const QString betaDir = dir.filePath("games/Beta");
        QVERIFY(QDir().mkpath(alphaDir));
        QVERIFY(QDir().mkpath(betaDir));

        // Build two tiny mod zips served from a local HTTP server.
        QVERIFY(write(dir.filePath("srcA/plugins/ModA.dll"), "MOD_A"));
        QVERIFY(write(dir.filePath("srcB/plugins/ModB.dll"), "MOD_B"));
        QCOMPARE(createTestZip(dir.filePath("modA.zip"), dir.filePath("srcA"), "."), 0);
        QCOMPARE(createTestZip(dir.filePath("modB.zip"), dir.filePath("srcB"), "."), 0);
        QFile fA(dir.filePath("modA.zip")), fB(dir.filePath("modB.zip"));
        QVERIFY(fA.open(QIODevice::ReadOnly) && fB.open(QIODevice::ReadOnly));
        const QByteArray bytesA = fA.readAll();
        const QByteArray bytesB = fB.readAll();

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &bytesA, &bytesB] {
                const QByteArray req = socket->readAll();
                const QByteArray body = req.startsWith("GET /modA") ? bytesA : bytesB;
                QTimer::singleShot(50, socket, [socket, body] {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size())
                                  + "\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            });
        });

        const QByteArray baseUrl = "http://127.0.0.1:" + QByteArray::number(server.serverPort());
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"ModA\",\"full_name\":\"Dev-ModA\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"1.0.0\",\"dependencies\":[],\"download_url\":\""
                          + baseUrl + "/modA.zip\"}]},"
                          "{\"name\":\"ModB\",\"full_name\":\"Dev-ModB\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"2.1.0\",\"dependencies\":[],\"download_url\":\""
                          + baseUrl + "/modB.zip\"}]}]"));

        // Build an .r2z payload with quoted profile name, one enabled mod, one disabled mod, and a bundled config.
        QVERIFY(write(dir.filePath("r2src/export.r2x"),
                      "profileName: \"Friends Pack\"\n"
                      "mods:\n"
                      "  - name: Dev-ModA\n"
                      "    version:\n"
                      "      major: 1\n"
                      "      minor: 0\n"
                      "      patch: 0\n"
                      "    enabled: true\n"
                      "  - name: Dev-ModB\n"
                      "    version:\n"
                      "      major: 2\n"
                      "      minor: 1\n"
                      "      patch: 0\n"
                      "    enabled: false\n"));
        QVERIFY(write(dir.filePath("r2src/config/dev.moda.cfg"), "[General]\nEnabled = true\n"));
        QCOMPARE(createTestZip(dir.filePath("pack.r2z"), dir.filePath("r2src"), "."), 0);
        QFile r2File(dir.filePath("pack.r2z"));
        QVERIFY(r2File.open(QIODevice::ReadOnly));
        const QString payload = QStringLiteral("#r2modman\n") + QString::fromLatin1(r2File.readAll().toBase64());

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", alphaDir, "BepInEx", "alpha", "", ""));
        QVERIFY(backend.addCustomGame("Beta", betaDir, "BepInEx", "", "", ""));

        backend.selectGameById("custom-alpha");
        backend.importR2ModmanCode(payload);
        QVERIFY(backend.busy());
        // Switch away mid-import: mods and configs must still land in Alpha, never Beta.
        backend.selectGameById("custom-beta");
        QTRY_VERIFY(!backend.busy());

        QVERIFY(QFileInfo::exists(alphaDir + "/BepInEx/plugins/ModA.dll"));
        QVERIFY(!QFileInfo::exists(alphaDir + "/BepInEx/plugins/ModB.dll"));
        QVERIFY(QFileInfo::exists(alphaDir + "/BepInEx/config/dev.moda.cfg"));
        QVERIFY(!QFileInfo::exists(betaDir + "/BepInEx/plugins/ModA.dll"));

        Deployer checkDeployer(dir.filePath("data"));
        const GameModState st = checkDeployer.loadState("custom-alpha");
        QCOMPARE(st.activeProfile, QString("Friends Pack"));
        const ProfileEntry *prof = st.findProfile("Friends Pack");
        QVERIFY(prof);
        QCOMPARE(prof->mods.size(), 2);
        QVERIFY(prof->mods[0].enabled);
        QVERIFY(!prof->mods[1].enabled);
    }

    void deployRevertsProtonOverridesWhenLastInjectorIsDisabled() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("game");
        const QString pfx = dir.filePath("pfx");
        const QString userReg = pfx + "/user.reg";
        QVERIFY(QDir().mkpath(gameDir));
        QVERIFY(write(userReg,
                      "WINE REGISTRY Version 2\n\n"
                      "[Software\\\\Wine\\\\DllOverrides] 1700000000\n"
                      "\"existing\"=\"native\"\n"));

        GameEntry game;
        game.id = "custom-proton-revert";
        game.title = "Proton Revert Test";
        game.installPath = gameDir;
        game.protonPrefix = pfx;
        game.isProton = true;
        game.loaderType = "BepInEx";

        const QString loaderSrc = dir.filePath("loader");
        QVERIFY(write(loaderSrc + "/winhttp.dll", "DLL"));
        QVERIFY(write(loaderSrc + "/doorstop_config.ini", "enabled=true\n"));
        QVERIFY(write(loaderSrc + "/BepInEx/core/BepInEx.dll", "CORE"));

        Deployer deployer(dir.filePath("data"));
        ModEntry hint;
        hint.id = "BepInEx-BepInExPack";
        QVERIFY(deployer.installFromPath(game, "Default", loaderSrc, hint));
        QVERIFY(deployer.deployProfile(game, "Default", true).ok);
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b"}));

        // Disabling the last DLL-injecting mod and redeploying must revert Modbox's override
        // while keeping the user's pre-existing override intact.
        QVERIFY(deployer.setModEnabled(game.id, "Default", "BepInEx-BepInExPack", false));
        QVERIFY(deployer.deployProfile(game, "Default", true).ok);
        QVERIFY(!ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b"}));
        QFile f(userReg);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString regText = QString::fromUtf8(f.readAll());
        QVERIFY(regText.contains("\"existing\"=\"native\""));
        QVERIFY(!regText.contains("\"winhttp\"=\"native,builtin\""));
    }

    void steamShortcutsVdfPreservesPerEntryAppIdWhenFieldsMissing() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        const QString game0 = dir.filePath("games/NoIdGame");
        const QString game1 = dir.filePath("games/WithIdGame");
        QVERIFY(QDir().mkpath(game0));
        QVERIFY(QDir().mkpath(game1));
        QVERIFY(write(game0 + "/NoId.exe", "MZ"));
        QVERIFY(write(game1 + "/WithId.exe", "MZ"));
        const quint32 appId1 = 3001234567U;
        const QString pfx1 = steam + "/steamapps/compatdata/" + QString::number(appId1) + "/pfx";
        QVERIFY(QDir().mkpath(pfx1));
        QVERIFY(write(pfx1 + "/user.reg", "WINE REGISTRY Version 2\n"));
        QVERIFY(write(steam + "/steamapps/libraryfolders.vdf",
                      "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + steam.toUtf8() + "\"\n\t}\n}\n"));

        // Construct binary shortcuts.vdf: entry "0" has no appid; entry "1" has appid + nested tags map.
        QByteArray vdf;
        auto addStr = [&](const QByteArray &k, const QByteArray &v) {
            vdf.append('\x01').append(k).append('\x00').append(v).append('\x00');
        };
        vdf.append('\x00').append("shortcuts").append('\x00');
        vdf.append('\x00').append("0").append('\x00');
        addStr("AppName", "NoIdGame");
        addStr("Exe", "\"" + (game0 + "/NoId.exe").toUtf8() + "\"");
        addStr("StartDir", "\"" + game0.toUtf8() + "\"");
        vdf.append('\x08');
        vdf.append('\x00').append("1").append('\x00');
        vdf.append('\x02').append("appid").append('\x00');
        char idBytes[4];
        qToLittleEndian(appId1, idBytes);
        vdf.append(idBytes, 4);
        addStr("AppName", "WithIdGame");
        addStr("Exe", "\"" + (game1 + "/WithId.exe").toUtf8() + "\"");
        addStr("StartDir", "\"" + game1.toUtf8() + "\"");
        vdf.append('\x00').append("tags").append('\x00');
        addStr("0", "favorite");
        vdf.append('\x08');
        vdf.append('\x08');
        vdf.append('\x08');
        vdf.append('\x08');
        QVERIFY(write(steam + "/userdata/12345/config/shortcuts.vdf", vdf));

        const QList<GameEntry> games = GameDiscovery::scanSteam(steam);
        QCOMPARE(games.size(), 2);
        bool sawWithId = false;
        for (const GameEntry &g : games) {
            if (g.title == "WithIdGame") {
                sawWithId = true;
                QCOMPARE(g.protonPrefix, pfx1);
            }
        }
        QVERIFY(sawWithId);
    }

    void universalBundleRestoresConfigsAndUe4ssChecksReadiness() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("bepinex-game");
        QVERIFY(write(gameDir + "/BepInEx/config/custom.cfg", "[Main]\nScale = 2.5\n"));

        GameEntry game;
        game.id = "custom-cfgtest";
        game.title = "Cfg Test";
        game.installPath = gameDir;
        game.loaderType = "BepInEx";

        const QString modDir = dir.filePath("mod1");
        QVERIFY(write(modDir + "/plugins/TestMod.dll", "DLL"));

        Deployer deployer(dir.filePath("data"));
        ModEntry hint;
        hint.id = "me-TestMod";
        hint.name = "TestMod";
        QVERIFY(deployer.installFromPath(game, "Default", modDir, hint));
        const GameModState st = deployer.loadState(game.id);
        const QString bundlePath = dir.filePath("pack.modbox.zip");
        QString err;
        QVERIFY2(PackSync::exportUniversalBundleZip(game, *st.findProfile("Default"), deployer, bundlePath, &err),
                 qPrintable(err));

        // Overwrite local config and verify importing the universal bundle restores the bundled config.
        QVERIFY(write(gameDir + "/BepInEx/config/custom.cfg", "[Main]\nScale = 1.0\n"));
        QString summary;
        QVERIFY2(PackSync::importUniversalBundle(game, "Restored", bundlePath, deployer, &summary, &err), qPrintable(err));
        QFile cfg(gameDir + "/BepInEx/config/custom.cfg");
        QVERIFY(cfg.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(cfg.readAll()).contains("Scale = 2.5"));

        // UE4SS readiness checks both loader files and Proton wiring when a prefix exists.
        const QString ueDir = dir.filePath("ue-game");
        QVERIFY(QDir().mkpath(ueDir + "/Pal/Content/Paks"));
        QVERIFY(QDir().mkpath(ueDir + "/Pal/Binaries/Win64"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data2"), true);
        QVERIFY(backend.addCustomGame("UE Game", ueDir, "UE4SS", "", "uegame", ""));
        QVERIFY(!backend.modSetupReady());
        QVERIFY(write(ueDir + "/Pal/Binaries/Win64/dwmapi.dll", "PROXY"));
        QVERIFY(write(ueDir + "/Pal/Binaries/Win64/ue4ss/UE4SS.dll", "CORE"));
        QVERIFY(write(ueDir + "/Pal/Binaries/Win64/ue4ss/UE4SS-settings.ini", "[Debug]\nConsoleEnabled = 0\n"));
        backend.rescanGames();
        QVERIFY(backend.modSetupReady());
        QVERIFY(backend.configFiles().contains("UE4SS-settings.ini"));

        // Removing a custom game removes it from custom.json and the game list.
        QVERIFY(backend.removeCustomGame("custom-ue-game"));
        QVERIFY(backend.games().isEmpty());
    }

    void unwrapsSingleWrapperFoldersAndWindowsBackslashes() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("bepinex-game");
        QVERIFY(QDir().mkpath(gameDir));
        GameEntry game;
        game.id = "custom-wrap";
        game.title = "Wrap Game";
        game.installPath = gameDir;
        game.loaderType = "BepInEx";

        // Nexus/GitHub-style single wrapper folder around BepInEx/plugins.
        QVERIFY(write(dir.filePath("wrapped/CoolMod-1234-1-0/BepInEx/plugins/Cool.dll"), "COOL"));
        Deployer deployer(dir.filePath("data"));
        ModEntry hint, installed;
        hint.id = "cool-mod";
        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("wrapped"), hint, &installed, &err), qPrintable(err));
        QCOMPARE(installed.files, QStringList{"BepInEx/plugins/Cool.dll"});

        // Windows-style backslashes inside a zip archive are normalized to real subdirectories.
        const QString bsStage = dir.filePath("bs-src");
        QVERIFY(write(bsStage + "/BepInEx\\plugins\\WinMod.dll", "WIN"));
        QCOMPARE(createTestZip(dir.filePath("win.zip"), bsStage, "."), 0);
        ModEntry hint2, installed2;
        hint2.id = "win-mod";
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("win.zip"), hint2, &installed2, &err), qPrintable(err));
        QCOMPARE(installed2.files, QStringList{"BepInEx/plugins/WinMod.dll"});
    }

    void detectsUpdatesInstallsAllUpdatesAndWarnsOnDependents() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("games/Alpha");
        QVERIFY(QDir().mkpath(gameDir));

        QVERIFY(write(dir.filePath("v2/plugins/CoreLib.dll"), "V2_CORE"));
        QCOMPARE(createTestZip(dir.filePath("core-v2.zip"), dir.filePath("v2"), "."), 0);
        QFile zf(dir.filePath("core-v2.zip"));
        QVERIFY(zf.open(QIODevice::ReadOnly));
        const QByteArray zipBytes = zf.readAll();

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &zipBytes] {
                socket->readAll();
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(zipBytes.size())
                              + "\r\nConnection: close\r\n\r\n" + zipBytes);
                socket->disconnectFromHost();
            });
        });

        const QByteArray dlUrl = "http://127.0.0.1:" + QByteArray::number(server.serverPort()) + "/core-v2.zip";
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"CoreLib\",\"full_name\":\"Dev-CoreLib\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"2.0.0\",\"dependencies\":[],\"download_url\":\""
                          + dlUrl + "\"}]}]"));

        // Install CoreLib v1.0.0 and AwesomeMod (which depends on Dev-CoreLib-1.0.0).
        GameEntry game;
        game.id = "custom-alpha";
        game.title = "Alpha";
        game.installPath = gameDir;
        game.loaderType = "BepInEx";
        Deployer deployer(dir.filePath("data"));
        QVERIFY(write(dir.filePath("v1/plugins/CoreLib.dll"), "V1_CORE"));
        QVERIFY(write(dir.filePath("app/plugins/AwesomeMod.dll"), "APP"));
        ModEntry coreHint;
        coreHint.id = "Dev-CoreLib";
        coreHint.name = "CoreLib";
        coreHint.version = "1.0.0";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("v1"), coreHint));
        ModEntry appHint;
        appHint.id = "Dev-AwesomeMod";
        appHint.name = "AwesomeMod";
        appHint.version = "1.0.0";
        appHint.dependencies = {"Dev-CoreLib-1.0.0"};
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("app"), appHint));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", gameDir, "BepInEx", "alpha", "", ""));

        // Cached catalog automatically detects CoreLib v1.0.0 -> v2.0.0 update.
        QCOMPARE(backend.outdatedModCount(), 1);
        backend.updateAllMods();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.outdatedModCount(), 0);
        QFile deployedCore(gameDir + "/BepInEx/plugins/CoreLib.dll");
        QVERIFY(deployedCore.open(QIODevice::ReadOnly));
        QCOMPARE(deployedCore.readAll(), QByteArray("V2_CORE"));

        // Disabling CoreLib warns that AwesomeMod depends on it.
        backend.toggleMod("Dev-CoreLib");
        QVERIFY2(backend.statusMessage().contains("AwesomeMod"), qPrintable(backend.statusMessage()));
    }

    void deploysAndConfiguresNativeLinuxBepInEx() {
        QTemporaryDir dir;
        const QString vsDir = dir.filePath("VampireSurvivors");
        QVERIFY(write(vsDir + "/VampireSurvivors.exe", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(write(vsDir + "/GameAssembly.so", "SO"));
        QVERIFY(write(vsDir + "/VampireSurvivors_Data/il2cpp_data/x", "x"));

        // Fake native Linux BepInEx 6 IL2CPP archive.
        const QString bepSrc = dir.filePath("bep-linux");
        QVERIFY(write(bepSrc + "/libdoorstop.so", "DOORSTOP"));
        QVERIFY(write(bepSrc + "/run_bepinex.sh", "#!/bin/sh\nexecutable_name=\"\"\nexec \"$executable_name\"\n"));
        QVERIFY(write(bepSrc + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll", "CORE"));
        QVERIFY(write(bepSrc + "/dotnet/System.Private.CoreLib.dll", "DOTNET"));

        GameEntry game;
        game.id = "steam-1794680";
        game.title = "Vampire Survivors";
        game.installPath = vsDir;
        game.loaderType = "BepInEx";
        game.isProton = false;

        Deployer deployer(dir.filePath("data"));
        ModEntry hint, installed;
        hint.id = "BepInEx-BepInExPack_IL2CPP_Linux";
        hint.name = "BepInExPack_IL2CPP_Linux";
        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", bepSrc, hint, &installed, &err), qPrintable(err));
        QVERIFY(installed.files.contains("libdoorstop.so"));
        QVERIFY(installed.files.contains("run_bepinex.sh"));
        QVERIFY(installed.files.contains("BepInEx/core/BepInEx.Unity.IL2CPP.dll"));
        QVERIFY(installed.files.contains("dotnet/System.Private.CoreLib.dll"));

        const DeployResult res = deployer.deployProfile(game, "Default", true);
        QVERIFY2(res.ok, qPrintable(res.message));
        QFileInfo runInfo(vsDir + "/run_bepinex.sh");
        QVERIFY(runInfo.exists());
#ifndef Q_OS_WIN
        QVERIFY(runInfo.isExecutable());
#endif
        QFile runFile(vsDir + "/run_bepinex.sh");
        QVERIFY(runFile.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(runFile.readAll()).contains("executable_name=\"VampireSurvivors.exe\""));

        const GameModState st = deployer.loadState(game.id);
        const ProtonReport report = ProtonBridge::inspect(game, *st.findProfile("Default"), dir.filePath("data"));
        QVERIFY(report.effectiveOverrides.isEmpty());
        QCOMPARE(report.steamLaunchOption, QString("./run_bepinex.sh %command%"));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Vampire Survivors", vsDir, "BepInEx", "", "vampiresurvivors", ""));
        QVERIFY(backend.modSetupReady());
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
#ifdef Q_OS_WIN
        QSKIP("Hyprland socket test is Linux/Unix-only");
#endif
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
        const QMap<QString, QJsonValue> english = readCatalog(sources + "/i18n/en.json");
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
        const QMap<QString, QJsonValue> english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QMap<QString, QJsonValue> catalog = readCatalog(file.filePath());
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
