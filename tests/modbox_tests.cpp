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
#include <QNetworkReply>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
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
