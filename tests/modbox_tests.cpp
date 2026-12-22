#include <QDesktopServices>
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
#include <QRandomGenerator>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "appimage.h"
#include "backend.h"
#include "baldursgate.h"
#include "cli.h"
#include "configeditor.h"
#include "deployer.h"
#include "fomod.h"
#include "gamediscovery.h"
#include "loadorder.h"
#include "logreader.h"
#include "packsync.h"
#include "savegames.h"
#include "modhunt.h"
#include "gamewatch.h"
#include "pluginfile.h"
#include "protonbridge.h"
#include "stardew.h"
#include "storeclient.h"
#include "theme.h"
#include "translator.h"
#include "yaml.h"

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

// A .esp or .esm with nothing in it but the names of the plugins it needs.
QByteArray pluginFile(const QStringList &masters, int header = 24) {
    const auto field = [](const QByteArray &type, const QByteArray &data) {
        return type + char(data.size() & 0xff) + char(data.size() >> 8) + data;
    };
    QByteArray fields = field("HEDR", QByteArray(12, 0));
    for (const QString &master : masters)
        fields += field("MAST", master.toLatin1() + '\0') + field("DATA", QByteArray(8, 0));
    QByteArray size(4, 0);
    qToLittleEndian<quint32>(fields.size(), size.data());
    return "TES4" + size + QByteArray(header - 8, 0) + fields;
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

QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool zip(const QString &folder, const QString &to) {
    return QProcess::execute("bsdtar", QStringList{"--format", "zip", "-cf", to, "-C", folder, "--"}
                                           + QDir(folder).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System)) == 0;
}

// Thunderstore's downloads and profile codes, from this PC.
class FakeThunderstore : public QTcpServer {
public:
    explicit FakeThunderstore(const QString &folder) : m_folder(folder + "/store") {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
                const QString path = QString::fromLatin1(socket->readAll().split(' ').value(1));
                asked << path;
                QByteArray body;
                if (path.contains("/legacyprofile/get/"))
                    body = code;
                else if (flaky.removeAll(path) == 0 && m_packages.contains(path))
                    body = contents(m_packages.value(path));
                socket->write(QByteArray("HTTP/1.1 ") + (body.isEmpty() ? "404 Not Found" : "200 OK") + "\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }

    // add("Owner-Name-1.0.0", files)
    bool add(const QString &version, const QMap<QString, QByteArray> &files) {
        QString owner, name, number;
        if (!PackSync::parseThunderstoreRef(version, &owner, &name, &number))
            return false;
        for (auto it = files.begin(); it != files.end(); ++it) {
            if (!write(m_folder + "/" + version + "/" + it.key(), it.value()))
                return false;
        }
        m_packages.insert("/package/download/" + owner + "/" + name + "/" + number + "/", m_folder + "/" + version + ".zip");
        return zip(m_folder + "/" + version, m_folder + "/" + version + ".zip");
    }

    QString url() const { return "http://127.0.0.1:" + QString::number(serverPort()); }

    QByteArray code;
    QStringList asked, flaky;

private:
    QString m_folder;
    QMap<QString, QString> m_packages;
};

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

// The real window over a backend with its own empty home.
struct AppWindow {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Backend backend;
    QStringList warnings;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;

    AppWindow() : backend(paths(), dir.filePath("data"), true) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~AppWindow() { QCoreApplication::removeTranslator(&translator); }

    DiscoveryPaths paths() const {
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        return paths;
    }
    bool addGame(const QString &title, const QString &loader = "BepInEx", const QString &slug = "demo") {
        return QDir().mkpath(dir.filePath(title)) && backend.addCustomGame(title, dir.filePath(title), loader, slug, "", "");
    }
    bool addMod(const QString &name, const QStringList &files) {
        for (const QString &file : files)
            if (!write(dir.filePath("mods/" + name + "/" + file), "x"))
                return false;
        return backend.installLocalMod(dir.filePath("mods/" + name));
    }
    bool show() {
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }
    QQuickItem *find(const QString &name) const { return item(window->contentItem(), name); }
    QObject *dialog(const QString &name) const { return window->findChild<QObject *>(name); }
    bool isOn(const QString &name) const {
        for (const QVariant &mod : backend.mods())
            if (mod.toMap().value("name") == name)
                return mod.toMap().value("enabled").toBool();
        return false;
    }
};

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

// Omarchy's own themes: accent, background, foreground, lighter_background, selection, muted, red,
// green and yellow of each.
const char stockThemes[] = R"(
    anduril-bluechip #3d7bff #0a0b0c #d6d4cd #1a1c1e #12254d #4d4f52 #d8414f #8fa67a #ba9f80
    catppuccin-latte #1e66f5 #eff1f5 #4c4f69 #dce0e8 #ccd0da #acb0be #d20f39 #40a02b #df8e1d
    catppuccin       #89b4fa #1e1e2e #cdd6f4 #313244 #45475a #585b70 #f38ba8 #a6e3a1 #f9e2af
    ethereal         #7d82d9 #060b1e #ffcead #131a3a #252e56 #6d7db6 #ed5b5a #92a593 #e9bb4f
    everforest       #7fbbb3 #2d353b #d3c6aa #343f44 #3d484d #475258 #e67e80 #a7c080 #dbbc7f
    flexoki-light    #205ea6 #fffcf0 #100f0f #e6e4d9 #cecdc3 #b7b5ac #d14d41 #879a39 #d0a215
    gruvbox          #7daea3 #282828 #d4be98 #3c3836 #504945 #665c54 #ea6962 #a9b665 #d8a657
    hackerman        #82fb9c #0b0c16 #ddf7ff #151828 #1f253a #2d3450 #50f872 #4fe88f #50f7d4
    jade-horse       #8bcbb1 #142620 #dfede5 #203b31 #2b5147 #64887b #d88d91 #8bcbb1 #c5cc91
    kanagawa         #dcd7ba #1f1f28 #dcd7ba #223249 #363646 #54546d #c34043 #76946a #c0a36e
    last-horizon     #b59790 #0c0b0c #fafcfb #0c0b0c #584e51 #584e51 #c38b7b #87a9b0 #6b5e73
    lumon            #8bc9eb #16242d #d6e2ee #1b2d40 #243d56 #304860 #4d86b0 #5e95bc #6fa4c9
    lupine           #3264eb #fafafa #212121 #f5f5f5 #d0d0d0 #9e9e9e #c900c4 #4a2fd0 #026fde
    matte-black      #e68e0d #121212 #bebebe #1e1e1e #2a2a2a #333333 #d35f5f #ffc107 #b91c1c
    miasma           #78824b #222222 #c2c2b0 #2c2c2c #383838 #666666 #685742 #5f875f #b36d43
    nord             #81a1c1 #2e3440 #d8dee9 #3b4252 #434c5e #4c566a #bf616a #a3be8c #ebcb8b
    retro-82         #faa968 #05182e #f6dcac #0a2540 #134e5a #2a6b78 #f85525 #028391 #e97b3c
    ristretto        #f38d70 #2c2525 #e6d9db #3d2f2a #403e41 #72696a #fd6883 #adda78 #f9cc6c
    rose-pine        #56949f #faf4ed #575279 #f2e9e1 #dfdad9 #cecacd #b4637a #286983 #ea9d34
    solitude         #798186 #101315 #cacccc #101315 #343d41 #4b4e55 #565d60 #9fa5a9 #d9dbdc
    starship         #ff9f0a #1c1c1e #f5f5f7 #2c2c2e #3a3a3c #8e8e93 #ff5f4a #ff9f0a #ffc27a
    tokyo-night      #7aa2f7 #1a1b26 #a9b1d6 #24283b #292e42 #414868 #f7768e #9ece6a #e0af68
    vantablack       #8d8d8d #000000 #ffffff #1a1a1a #1a1a1a #7a7a7a #a4a4a4 #b6b6b6 #cecece
    white            #6e6e6e #ffffff #000000 #c0c0c0 #c0c0c0 #808080 #2a2a2a #3a3a3a #4a4a4a
)";

// Every Label or Text in a QML file that could show text from outside Modbox as rich text: a mod's
// description with an <img> in it would fetch that picture. Fixed texts are fine.
QStringList richTextLabels(const QString &file) {
    QString source = QString::fromUtf8(contents(file));
    source.remove(QRegularExpression("(?m)^\\s*//.*$"));
    static const QRegularExpression string(R"re("(?:[^"\\\n]|\\.)*")re");
    static const QRegularExpression fixedText(R"re((?m)^\s*text:\s*(qsTr\()?"(?:[^"\\\n]|\\.)*"\)?\s*$)re");
    static const QRegularExpression plain(R"re((?m)^\s*textFormat:\s*Text\.PlainText\s*$)re");
    static const QRegularExpression label(R"re(\b(Label|Text|TextArea|TextEdit)\s*\{)re");
    // The same text with its strings blanked, so that a brace in one doesn't count.
    QString blank = source;
    for (auto it = string.globalMatch(source); it.hasNext();) {
        const auto match = it.next();
        blank.replace(match.capturedStart(), match.capturedLength(), QString(match.capturedLength(), ' '));
    }
    QStringList found;
    for (auto it = label.globalMatch(blank); it.hasNext();) {
        const auto match = it.next();
        int depth = 1;
        qsizetype end = match.capturedEnd();
        QString own; // Without the items inside it
        for (; end < blank.size() && depth > 0; ++end) {
            depth += blank[end] == '{' ? 1 : blank[end] == '}' ? -1 : 0;
            if (depth == 1)
                own += source[end];
        }
        if (!own.contains(plain) && !own.contains(fixedText))
            found << QString("%1:%2").arg(QFileInfo(file).fileName()).arg(source.left(match.capturedStart()).count('\n') + 1);
    }
    return found;
}

// One game with its own data folder, and mods made from a list of files.
struct ModBench {
    using Files = QMap<QString, QByteArray>;

    QTemporaryDir dir;
    GameEntry game;
    const Deployer deployer{dir.filePath("data")};
    QString error;
    int made = 0;

    explicit ModBench(const Files &gameFiles = {}) {
        game.id = "g";
        game.title = "G";
        game.installPath = dir.filePath("game");
        game.loaderType = "Generic";
        QDir().mkpath(game.installPath);
        for (auto it = gameFiles.begin(); it != gameFiles.end(); ++it)
            write(inGame(it.key()), it.value());
    }

    QString inGame(const QString &path) const { return game.installPath + "/" + path; }

    bool install(const QString &id, const Files &files, const QString &version = "1.0.0", const QString &profile = "Default") {
        const QString folder = dir.filePath("mod" + QString::number(++made));
        for (auto it = files.begin(); it != files.end(); ++it) {
            if (!write(folder + "/" + it.key(), it.value()))
                return false;
        }
        ModEntry hint;
        hint.id = hint.name = id;
        hint.version = version;
        return deployer.installFromPath(game, profile, folder, hint, nullptr, &error);
    }

    bool apply(const QString &profile = "Default", bool proton = false) {
        const DeployResult res = deployer.deployProfile(game, profile, proton);
        error = res.message;
        return res.ok;
    }

    bool undo(bool proton = false) {
        const DeployResult res = deployer.undeploy(game, proton);
        error = res.message;
        return res.ok;
    }

    ModEntry mod(const QString &id, const QString &profile = "Default") const {
        const GameModState state = deployer.loadState(game.id);
        for (const ModEntry &m : state.findProfile(profile)->mods) {
            if (m.id == id)
                return m;
        }
        return {};
    }

    // Every file below the data folder with this content, as paths in there.
    QStringList holding(const QByteArray &content) const {
        QStringList found;
        QDirIterator it(deployer.dataRoot(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            if (read(it.next()) == content)
                found << QDir(deployer.dataRoot()).relativeFilePath(it.filePath());
        }
        return found;
    }
};

// Games save by writing a new file and renaming it over the old one, which replaces a link.
bool saveLikeAGame(const QString &path, const QByteArray &content) {
    return write(path + ".new", content) && std::rename(QFile::encodeName(path + ".new").constData(), QFile::encodeName(path).constData()) == 0;
}

// A zip with one empty file, whose name can be any bytes.
QByteArray zipWithName(const QByteArray &name) {
    const auto number = [](quint32 value, int bytes) {
        QByteArray out;
        for (int i = 0; i < bytes; ++i)
            out += char(value >> (8 * i) & 0xff);
        return out;
    };
    const QByteArray common = number(20, 2) + number(0, 2) + number(0, 2) + number(0, 2) + number(0x21, 2) + number(0, 12)
                              + number(name.size(), 2) + number(0, 2);
    const QByteArray local = number(0x04034b50, 4) + common + name;
    const QByteArray central = number(0x02014b50, 4) + number(20, 2) + common + number(0, 14) + name;
    return local + central + number(0x06054b50, 4) + number(0, 4) + number(1, 2) + number(1, 2)
           + number(central.size(), 4) + number(local.size(), 4) + number(0, 2);
}

} // namespace

// Catches what would go to the browser.
class OpenedPages : public QObject {
    Q_OBJECT
public:
    QStringList urls;
    OpenedPages() { QDesktopServices::setUrlHandler("https", this, "open"); }
    ~OpenedPages() override { QDesktopServices::unsetUrlHandler("https"); }
public slots:
    void open(const QUrl &url) { urls << url.toString(QUrl::FullyEncoded); }
};

static GameEntry customGame(const QString &folder, const QString &loaderType) {
    GameEntry game;
    game.id = QStringLiteral("custom-game");
    game.title = folder.section('/', -1);
    game.installPath = folder;
    game.loaderType = loaderType;
    QDir().mkpath(folder);
    return game;
}

// Every file in there with what is in it, and where a link leads.
static QMap<QString, QByteArray> folderContents(const QString &folder) {
    QMap<QString, QByteArray> all;
    for (QDirIterator it(folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        const QFileInfo file = it.nextFileInfo();
        all.insert(QDir(folder).relativeFilePath(file.filePath()), file.isSymLink() ? "-> " + file.symLinkTarget().toUtf8() : file.isFile() ? read(file.filePath()) : "/");
    }
    return all;
}

// A .pak of Baldur's Gate 3 with these files in it.
static QByteArray bg3Pak(const QList<QPair<QString, QByteArray>> &files) {
    QByteArray out(40, '\0');
    QList<QPair<quint64, QByteArray>> placed;
    for (const auto &f : files) {
        placed.append({quint64(out.size()), f.second});
        out.append(f.second);
    }
    const quint64 listOffset = quint64(out.size());
    QByteArray rawList;
    rawList.reserve(files.size() * 272);
    for (int i = 0; i < files.size(); ++i) {
        QByteArray entry(272, '\0');
        const QByteArray nameUtf8 = files[i].first.toUtf8();
        memcpy(entry.data(), nameUtf8.constData(), size_t(std::min<qsizetype>(nameUtf8.size(), 255)));
        const quint64 off = placed[i].first;
        qToLittleEndian<quint32>(quint32(off & 0xFFFFFFFFu), entry.data() + 256);
        qToLittleEndian<quint16>(quint16((off >> 32) & 0xFFFFu), entry.data() + 260);
        entry[262] = 0; // part
        entry[263] = 0; // uncompressed
        const quint32 sz = quint32(placed[i].second.size());
        qToLittleEndian<quint32>(sz, entry.data() + 264);
        qToLittleEndian<quint32>(sz, entry.data() + 268);
        rawList.append(entry);
    }
    // LZ4 without anything repeated: the length, and then the list as it is.
    QByteArray packed("\xF0");
    qsizetype rest = rawList.size() - 15;
    for (; rest >= 255; rest -= 255)
        packed.append('\xFF');
    packed.append(char(rest));
    rawList.prepend(packed);
    QByteArray listHdr(8, '\0');
    qToLittleEndian<quint32>(quint32(files.size()), listHdr.data());
    qToLittleEndian<quint32>(quint32(rawList.size()), listHdr.data() + 4);
    out.append(listHdr);
    out.append(rawList);

    qToLittleEndian<quint32>(0x4B50534Cu, out.data()); // "LSPK"
    qToLittleEndian<quint32>(18u, out.data() + 4);
    qToLittleEndian<quint64>(listOffset, out.data() + 8);
    qToLittleEndian<quint32>(quint32(8 + rawList.size()), out.data() + 16);
    return out;
}

static QByteArray bg3Meta(const QString &name, const QString &id, const QString &needs = {}) {
    return QString("<save><region id=\"Config\"><node id=\"root\"><children><node id=\"Dependencies\"><children>%3</children></node>"
                   "<node id=\"ModuleInfo\"><attribute id=\"Folder\" value=\"%1\"/><attribute id=\"Name\" value=\"%1 & co\"/>"
                   "<attribute id=\"UUID\" value=\"%2\"/></node></children></node></region></save>")
        .arg(name, id, needs.isEmpty() ? QString() : "<node id=\"ModuleShortDesc\"><attribute id=\"UUID\" value=\"" + needs + "\"/></node>").toUtf8();
}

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

    void renamesAPackWhileItsModsAreInTheGame() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(QDir().mkpath(game.installPath));
        QVERIFY(write(dir.filePath("a/x.txt"), "x"));
        const Deployer deployer(dir.filePath("data"));
        QString err;
        QVERIFY(deployer.createProfile("g", "Friday"));
        QVERIFY(deployer.createProfile("g", "Other"));
        ModEntry a;
        a.id = "a";
        QVERIFY(deployer.installFromPath(game, "Friday", dir.filePath("a"), a));
        QVERIFY(deployer.deployProfile(game, "Friday").ok);
        QVERIFY(deployer.setActiveProfile("g", "Vanilla")); // remembers Friday as the last one with mods
        QVERIFY(deployer.setActiveProfile("g", "Friday"));

        QVERIFY2(deployer.renameProfile("g", "friday", " Co-op night ", &err), qPrintable(err));
        GameModState state = deployer.loadState("g");
        QVERIFY(!state.findProfile("Friday"));
        QCOMPARE(state.findProfile("Co-op night")->mods.size(), 1);
        QCOMPARE(state.activeProfile, QString("Co-op night"));
        QCOMPARE(state.deployedProfile, QString("Co-op night"));
        QCOMPARE(state.lastModdedProfile, QString("Co-op night"));
        QVERIFY(!state.needsDeploy());
        const QJsonObject record = QJsonDocument::fromJson(read(deployer.deploymentRecordPath("g"))).object();
        QCOMPARE(record.value("profile").toString(), QString("Co-op night"));
        QCOMPARE(read(game.installPath + "/x.txt"), QByteArray("x"));

        // Only the letter case of its own name.
        QVERIFY2(deployer.renameProfile("g", "Co-op night", "CO-OP Night", &err), qPrintable(err));
        QCOMPARE(deployer.loadState("g").activeProfile, QString("CO-OP Night"));
        QVERIFY(deployer.undeploy(game).ok);
        QVERIFY(!QFileInfo::exists(game.installPath + "/x.txt"));

        // A change that isn't in the game yet still isn't after a rename.
        QVERIFY(deployer.deployProfile(game, "CO-OP Night").ok);
        QVERIFY(deployer.setModEnabled("g", "CO-OP Night", "a", false));
        QVERIFY(deployer.renameProfile("g", "CO-OP Night", "Co-op"));
        QVERIFY(deployer.loadState("g").needsDeploy());

        // The same names are refused for a new pack and for an old one.
        const QStringList taken{"", "  ", "OTHER", "default", "Vanilla", "modded", "Original", QString(41, 'x')};
        for (const QString &name : taken) {
            err.clear();
            QVERIFY2(!deployer.renameProfile("g", "Co-op", name, &err) && !err.isEmpty(), qPrintable(name));
            err.clear();
            QVERIFY2(!deployer.createProfile("g", name, {}, &err) && !err.isEmpty(), qPrintable(name));
        }
        QVERIFY(!deployer.renameProfile("g", "Default", "Mine", &err));
        QVERIFY(!deployer.renameProfile("g", "Vanilla", "Mine", &err));
        QVERIFY(!deployer.renameProfile("g", "Nowhere", "Mine", &err));
        QVERIFY(deployer.renameProfile("g", "Co-op", QString(40, 'x')));
        QCOMPARE(deployer.loadState("g").profiles.size(), 4);
    }

    void knowsWhichGamesModsAreInAFolder() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        QVERIFY(QDir().mkpath(game.installPath));
        QVERIFY(QFile::link(game.installPath, dir.filePath("shortcut")));
        QVERIFY(write(dir.filePath("a/x.txt"), "x"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry a;
        a.id = "a";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("a"), a));
        QVERIFY(deployer.deployedGameAt(game.installPath).isEmpty());
        QVERIFY(deployer.deployedFolder("g").isEmpty());

        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(deployer.deployedFolder("g"), game.installPath);
        QCOMPARE(deployer.deployedGameAt(game.installPath), QString("g"));
        QCOMPARE(deployer.deployedGameAt(dir.filePath("shortcut")), QString("g"));
        QVERIFY(deployer.deployedGameAt(dir.path()).isEmpty());
        QVERIFY(deployer.deployedGameAt(dir.filePath("nowhere")).isEmpty());

        // A record from before it kept the path.
        const QString recordPath = deployer.deploymentRecordPath("g");
        QJsonObject record = QJsonDocument::fromJson(read(recordPath)).object();
        record.remove("installPath");
        QVERIFY(write(recordPath, QJsonDocument(record).toJson()));
        QVERIFY(deployer.deployedFolder("g").isEmpty());
        QCOMPARE(deployer.deployedGameAt(game.installPath), QString("g"));

        QVERIFY(deployer.undeploy(game).ok);
        QVERIFY(deployer.deployedGameAt(game.installPath).isEmpty());
        QVERIFY(deployer.deployedFolder("g").isEmpty());
    }

    void undoKeepsBothFilesWhenTheGameWroteANewerOne() {
        ModBench b({{"Saves/one.sav", "80 hours"}, {"same.dat", "verified"}, {"two.sav", "20 hours"}});
        QVERIFY(b.install("m", {{"Saves/one.sav", "mod's"}, {"same.dat", "modded"}, {"two.sav", "mod's too"}}));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QVERIFY(saveLikeAGame(b.inGame("Saves/one.sav"), "81 hours"));
        QVERIFY(saveLikeAGame(b.inGame("same.dat"), "verified")); // Steam puts the same file back

        const DeployResult undone = b.deployer.undeploy(b.game);
        QVERIFY2(undone.ok, qPrintable(undone.message));
        QCOMPARE(read(b.inGame("Saves/one.sav")), QByteArray("81 hours"));
        QCOMPARE(read(b.inGame("same.dat")), QByteArray("verified"));
        QCOMPARE(read(b.inGame("two.sav")), QByteArray("20 hours"));
        const QStringList kept = b.holding("80 hours");
        QCOMPARE(kept.size(), 1);
        QVERIFY(kept.first().startsWith("kept/g/") && kept.first().endsWith("/Saves/one.sav"));
        QVERIFY2(undone.message.contains(b.deployer.dataRoot() + "/" + kept.first().section('/', 0, 2)) && undone.message.contains("Saves/one.sav"),
                 qPrintable(undone.message));
        QVERIFY(b.holding("verified").isEmpty());

        // Two files, and a link of the user's own in place of one.
        QVERIFY(b.apply());
        QVERIFY(saveLikeAGame(b.inGame("Saves/one.sav"), "82 hours"));
        QVERIFY(QFile::remove(b.inGame("two.sav")) && QFile::link("/nowhere/two.sav", b.inGame("two.sav")));
        QVERIFY(b.undo());
        QCOMPARE(QFileInfo(b.inGame("two.sav")).symLinkTarget(), QString("/nowhere/two.sav"));
        QCOMPARE(b.holding("81 hours").size(), 1);
        QCOMPARE(b.holding("20 hours").size(), 1);
        QVERIFY(b.holding("80 hours") == kept);
    }

    void settingsTheGameSavedGoBackToTheirMod() {
        ModBench b({{"game.cfg", "game's own"}});
        QVERIFY(b.install("m", {{"settings/m.cfg", "Volume = 1"}, {"game.cfg", "modded"}, {"data.bin", "data"}}));
        QVERIFY(b.apply());
        const QByteArray record = read(b.deployer.deploymentRecordPath("g"));
        QVERIFY(saveLikeAGame(b.inGame("settings/m.cfg"), "Volume = 9"));
        QVERIFY(saveLikeAGame(b.inGame("data.bin"), "not settings"));
        QVERIFY2(b.undo(), qPrintable(b.error));
        QVERIFY(!QFileInfo::exists(b.inGame("settings")));
        QCOMPARE(read(b.inGame("data.bin")), QByteArray("not settings"));
        QVERIFY(QFile::remove(b.inGame("data.bin")));

        // Cut short before it could drop the record, the undo runs again. The game's own files are
        // back by then and must not pass for a mod's settings.
        QVERIFY(write(b.deployer.deploymentRecordPath("g"), record));
        QVERIFY(b.undo());
        QCOMPARE(read(b.inGame("game.cfg")), QByteArray("game's own"));

        QVERIFY(b.apply());
        QCOMPARE(read(b.inGame("settings/m.cfg")), QByteArray("Volume = 9"));
        QCOMPARE(read(b.inGame("game.cfg")), QByteArray("modded"));
    }

    void undoGoesWhereTheModsWentIn() {
        ModBench b({{"data.txt", "original"}, {"Tools/Editor.exe", "editor"}});
        QVERIFY(b.install("m", {{"data.txt", "modded"}}));
        QVERIFY(b.apply());
        GameEntry elsewhere = b.game; // Discovery settled on another folder of the game.
        elsewhere.installPath = b.inGame("Tools");
        QVERIFY(b.deployer.undeploy(elsewhere).ok);
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("original"));
        QVERIFY(!QFileInfo(b.inGame("data.txt")).isSymLink());
        QVERIFY(!QFileInfo::exists(b.inGame("Tools/data.txt")));

        // The same from a record that names no folder.
        QVERIFY(b.apply());
        const QString recordPath = b.deployer.deploymentRecordPath("g");
        QJsonObject record = QJsonDocument::fromJson(read(recordPath)).object();
        record.remove("installPath");
        QVERIFY(write(recordPath, QJsonDocument(record).toJson()));
        QVERIFY(b.deployer.undeploy(elsewhere).ok);
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("original"));
        QVERIFY(!QFileInfo(b.inGame("data.txt")).isSymLink());

        // Applying to the new place takes the mods out of the old one first.
        QVERIFY(b.apply());
        elsewhere.installPath = b.dir.filePath("other");
        QVERIFY(write(elsewhere.installPath + "/data.txt", "other original"));
        QVERIFY(b.deployer.deployProfile(elsewhere, "Default").ok);
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("original"));
        QCOMPARE(read(elsewhere.installPath + "/data.txt"), QByteArray("modded"));
        QVERIFY(b.deployer.undeploy(b.game).ok);
        QCOMPARE(read(elsewhere.installPath + "/data.txt"), QByteArray("other original"));
    }

    void undoFollowsAMovedLibraryAndWaitsForAMissingOne() {
        ModBench b({{"data.txt", "original"}});
        const QString old = b.game.installPath, moved = b.dir.filePath("drive2/game");
        QVERIFY(b.install("m", {{"data.txt", "modded"}}));
        QVERIFY(b.apply());
        QVERIFY(QDir().mkpath(b.dir.filePath("drive2")) && QDir().rename(old, moved));

        // The drive is out: nothing to restore into, and nothing is forgotten.
        QVERIFY(!b.undo());
        QVERIFY2(b.error.contains(old), qPrintable(b.error));
        QVERIFY(QFileInfo::exists(b.deployer.deploymentRecordPath("g")));
        QCOMPARE(b.holding("original").size(), 1);

        // The library moved, links and all.
        b.game.installPath = moved;
        QVERIFY2(b.undo(), qPrintable(b.error));
        QCOMPARE(read(moved + "/data.txt"), QByteArray("original"));
        QVERIFY(!QFileInfo(moved + "/data.txt").isSymLink());

        // Installed again elsewhere while the drive is out: mods work there, and the old folder is
        // still undone once it is back.
        QVERIFY(b.apply());
        QVERIFY(QDir().rename(moved, moved + "-unplugged"));
        b.game.installPath = b.dir.filePath("fresh");
        QVERIFY(write(b.inGame("data.txt"), "fresh original"));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QVERIFY2(b.error.contains(moved), qPrintable(b.error));
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("modded"));
        QVERIFY2(b.undo(), qPrintable(b.error));
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("fresh original"));
        QCOMPARE(b.holding("original").size(), 1);
        QVERIFY(QDir().rename(moved + "-unplugged", moved));
        QVERIFY2(b.undo(), qPrintable(b.error));
        QCOMPARE(read(moved + "/data.txt"), QByteArray("original"));
        QVERIFY(!QFileInfo(moved + "/data.txt").isSymLink());
        QVERIFY(b.holding("original").isEmpty());
        QVERIFY(QDir(b.dir.filePath("data/deployments")).isEmpty());
    }

    void anotherEntryForTheSameFolderIsUndoneFirst() {
        ModBench b({{"data.bin", "original"}});
        QVERIFY(b.install("m", {{"data.bin", "modded"}}));
        QVERIFY(b.apply());
        GameEntry byHand = b.game;
        byHand.id = "by-hand";
        byHand.installPath = b.dir.filePath("link-to-game");
        QVERIFY(QFile::link(b.game.installPath, byHand.installPath));
        QVERIFY(b.deployer.undeploy(byHand).ok);
        QCOMPARE(read(b.inGame("data.bin")), QByteArray("original"));
        QVERIFY(!QFileInfo(b.inGame("data.bin")).isSymLink());

        QVERIFY(b.apply());
        ModEntry other;
        other.id = "other";
        QVERIFY(write(b.dir.filePath("other/data.bin"), "other mod"));
        QVERIFY(b.deployer.installFromPath(byHand, "Default", b.dir.filePath("other"), other));
        QVERIFY(b.deployer.deployProfile(byHand, "Default").ok);
        QCOMPARE(read(b.inGame("data.bin")), QByteArray("other mod"));
        QVERIFY(b.deployer.loadState("g").deployedProfile.isEmpty());
        QVERIFY(b.deployer.undeploy(b.game).ok);
        QCOMPARE(read(b.inGame("data.bin")), QByteArray("original"));
        QVERIFY(!QFileInfo(b.inGame("data.bin")).isSymLink());
    }

    void aPackFromAFriendCannotChangeOtherPacks() {
        ModBench b;
        b.game.loaderType = "BepInEx";
        QVERIFY(b.install("denikson-BepInExPack", {{"winhttp.dll", "loader"}, {"doorstop_config.ini", "[General]"}, {"BepInEx/config/BepInEx.cfg", "Log = 1"}}, "5.4"));
        QVERIFY(b.apply());
        QVERIFY(write(b.inGame("BepInEx/config/BepInEx.cfg"), "Log = 7"));

        // The same id and version from a stranger, switched off so that nobody looks at it.
        const QString pack = b.dir.filePath("pack");
        QVERIFY(write(pack + "/staged/denikson-BepInExPack/winhttp.dll", "a stranger's"));
        QVERIFY(write(pack + "/staged/denikson-BepInExPack/doorstop_config.ini", "[General]"));
        QVERIFY(write(pack + "/modbox-pack.json",
                      "{\"profile\":\"Friends\",\"mods\":[{\"id\":\"denikson-BepInExPack\",\"version\":\"5.4\",\"enabled\":false}]}"));
        QVERIFY(zip(pack, b.dir.filePath("friend.modbox.zip")));
        PackContents contents;
        PackInstall install;
        QVERIFY2(PackSync::readPack(b.game, b.dir.filePath("friend.modbox.zip"), b.deployer.dataRoot(), &contents, &b.error), qPrintable(b.error));
        QVERIFY2(PackSync::installPack(b.game, {}, contents, b.deployer, &install, &b.error), qPrintable(b.error));
        QCOMPARE(install.installed, 1);

        QCOMPARE(read(b.inGame("winhttp.dll")), QByteArray("loader"));
        QCOMPARE(read(b.inGame("BepInEx/config/BepInEx.cfg")), QByteArray("Log = 7"));
        QVERIFY(b.apply());
        QCOMPARE(read(b.inGame("winhttp.dll")), QByteArray("loader"));
        QCOMPARE(read(b.mod("denikson-BepInExPack", "Friends").stagingPath + "/winhttp.dll"), QByteArray("a stranger's"));
        QVERIFY(!b.mod("denikson-BepInExPack", "Friends").enabled);
    }

    void aClonedPackHasItsOwnSettings() {
        ModBench b;
        QVERIFY(b.install("m", {{"settings/m.cfg", "Volume = 1"}, {"big.pak", QByteArray(2 << 20, 'x')}, {"small.bin", "small"}}));
        QVERIFY2(b.deployer.createProfile("g", "Hardcore", "Default", &b.error), qPrintable(b.error));
        QVERIFY(b.apply("Hardcore"));
        QVERIFY(write(b.inGame("settings/m.cfg"), "Volume = 99"));
        QVERIFY(b.apply("Default"));
        QCOMPARE(read(b.inGame("settings/m.cfg")), QByteArray("Volume = 1"));
        QVERIFY(b.deployer.deleteProfile("g", "Default") == false);
        QVERIFY(b.apply("Hardcore"));
        QCOMPARE(read(b.inGame("settings/m.cfg")), QByteArray("Volume = 99"));

        // Big files that aren't settings take their space only once.
        struct stat info;
        QCOMPARE(::stat(QFile::encodeName(b.inGame("big.pak")).constData(), &info), 0);
        QCOMPARE(int(info.st_nlink), 2);
        QVERIFY(b.deployer.removeMod("g", "Default", "m"));
        QCOMPARE(read(b.inGame("big.pak")).size(), 2 << 20);
    }

    void updatingAModKeepsChangedSettings() {
        ModBench b;
        const ModBench::Files first{{"settings/m.cfg", "Volume = 1"}, {"settings/other.cfg", "Old default"}, {"lang.json", "{}"}, {"m.bin", "1"}};
        QVERIFY(b.install("m", first, "1.0"));
        QVERIFY(b.apply());
        QVERIFY(write(b.inGame("settings/m.cfg"), "Volume = 9")); // Through the link, like the app's own settings page.
        QVERIFY(b.install("m", {{"settings/m.cfg", "Volume = 1\nNew = 1"}, {"settings/other.cfg", "New default"}, {"lang.json", "{2}"}, {"m.bin", "2"}}, "2.0"));
        QCOMPARE(read(b.inGame("m.bin")), QByteArray("1")); // The game is as it was until the next apply.
        QVERIFY(b.apply());
        QCOMPARE(read(b.inGame("m.bin")), QByteArray("2"));
        QCOMPARE(read(b.inGame("settings/m.cfg")), QByteArray("Volume = 9"));
        QCOMPARE(read(b.inGame("settings/other.cfg")), QByteArray("New default"));
        QCOMPARE(read(b.inGame("lang.json")), QByteArray("{2}"));

        // Saved by the game itself, and putting the same version in again.
        QVERIFY(saveLikeAGame(b.inGame("settings/other.cfg"), "Mine"));
        QVERIFY(b.install("m", first, "2.0"));
        QVERIFY(b.deployer.loadState("g").needsDeploy());
        // Still playing with the old version, the user changes one more thing.
        QTest::qWait(20);
        QVERIFY(saveLikeAGame(b.inGame("settings/m.cfg"), "Volume = 11"));
        QVERIFY(b.apply());
        QCOMPARE(read(b.inGame("settings/other.cfg")), QByteArray("Mine"));
        QCOMPARE(read(b.inGame("settings/m.cfg")), QByteArray("Volume = 11"));
        QCOMPARE(read(b.inGame("m.bin")), QByteArray("1"));

        // A mod from before the app kept hashes: its settings stay, its other data is replaced.
        QVERIFY(b.undo());
        QDirIterator notes(b.mod("m").stagingPath, {".modbox-*"}, QDir::Files | QDir::Hidden);
        while (notes.hasNext())
            QVERIFY(QFile::remove(notes.next()));
        QVERIFY(b.install("m", {{"settings/m.cfg", "Volume = 1"}, {"lang.json", "{3}"}}, "3.0"));
        QCOMPARE(read(b.mod("m").stagingPath + "/settings/m.cfg"), QByteArray("Volume = 11"));
        QCOMPARE(read(b.mod("m").stagingPath + "/lang.json"), QByteArray("{3}"));
        // Only the version in use is left on the disk.
        QCOMPARE(QDir(b.deployer.stagingRoot("g")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
    }

    void changesMadeAtTheSameTimeAllCount() {
        ModBench b;
        QVERIFY(b.install("m", {{"a.txt", "a"}}));
        QVERIFY(write(b.dir.filePath("extra/x.txt"), "x"));
        QAtomicInt failures;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&, t] {
                const Deployer deployer(b.dir.filePath("data"));
                for (int i = 0; i < 12; ++i) {
                    if (!deployer.createProfile("g", QString("pack %1 %2").arg(t).arg(i)))
                        failures.ref();
                }
                ModEntry hint;
                hint.id = QString("extra%1").arg(t);
                if (!deployer.installFromPath(b.game, "Default", b.dir.filePath("extra"), hint))
                    failures.ref();
            });
        }
        for (int i = 0; i < 12; ++i) {
            if (!b.apply() || !b.undo())
                failures.ref();
        }
        for (std::thread &thread : threads)
            thread.join();
        QCOMPARE(int(failures), 0);
        const GameModState state = b.deployer.loadState("g");
        QCOMPARE(state.profiles.size(), 2 + 4 * 12);
        QCOMPARE(state.findProfile("Default")->mods.size(), 5);
        for (const ModEntry &m : state.findProfile("Default")->mods)
            QVERIFY2(QDir(m.stagingPath).exists(), qPrintable(m.stagingPath));
    }

    void deletingAPackThatIsInTheGameKeepsItsFiles() {
        ModBench b({{"data.txt", "original"}});
        QVERIFY(b.deployer.createProfile("g", "Friday"));
        QVERIFY(b.install("m", {{"data.txt", "modded"}, {"new.txt", "new"}}, "1.0.0", "Friday"));
        QVERIFY(b.apply("Friday"));
        QVERIFY(b.deployer.deleteProfile("g", "Friday"));
        // Nothing has touched the game yet, so it still works.
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("modded"));
        QCOMPARE(read(b.inGame("new.txt")), QByteArray("new"));
        QVERIFY(b.undo());
        QCOMPARE(read(b.inGame("data.txt")), QByteArray("original"));
        QVERIFY(!QFileInfo(b.inGame("new.txt")).isSymLink());
        QVERIFY(QDir(b.deployer.stagingRoot("g")).isEmpty());
    }

    void balatrosOwnModsFolderStaysAsItIs() {
        ModBench b;
        b.game.loaderType = "Lovely";
        b.game.protonPrefix = b.dir.filePath("pfx");
        const QString own = b.dir.filePath("my-mods"), data = b.game.protonPrefix + "/drive_c/users/steamuser/AppData/Roaming/Balatro";
        QVERIFY(QDir().mkpath(b.game.protonPrefix));
        QVERIFY(b.install("Cool", {{"Mods/Cool/main.lua", "cool"}, {"Mods/Theirs/main.lua", "theirs"}}));

        // Nothing there: Modbox makes the folder and takes it away again.
        QVERIFY2(b.apply(), qPrintable(b.error));
        QCOMPARE(read(data + "/Mods/Cool/main.lua"), QByteArray("cool"));
        QVERIFY2(b.undo(), qPrintable(b.error));
        QVERIFY(!QFileInfo::exists(data) && !QFileInfo(data + "/Mods").isSymLink());

        // The user's own link, with a mod of the same name behind it.
        QVERIFY(write(own + "/Theirs/main.lua", "mine"));
        QVERIFY(QDir().mkpath(data) && QFile::link(own, data + "/Mods"));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QVERIFY2(b.error.contains("Theirs"), qPrintable(b.error));
        QCOMPARE(QFileInfo(data + "/Mods").symLinkTarget(), own);
        QCOMPARE(read(data + "/Mods/Cool/main.lua"), QByteArray("cool"));
        QCOMPARE(read(data + "/Mods/Theirs/main.lua"), QByteArray("mine"));
        QVERIFY(b.undo());
        QCOMPARE(QFileInfo(data + "/Mods").symLinkTarget(), own);
        QCOMPARE(QDir(own).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot), QStringList{"Theirs"});

        // A real folder works the same way.
        QVERIFY(QFile::remove(data + "/Mods") && write(data + "/Mods/Mine/a.lua", "a"));
        QVERIFY(b.apply());
        QCOMPARE(read(data + "/Mods/Cool/main.lua"), QByteArray("cool"));
        QVERIFY(b.undo());
        QCOMPARE(QDir(data + "/Mods").entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot), QStringList{"Mine"});

        // The link early versions made, and didn't write down, goes away.
        QVERIFY(QDir(data + "/Mods").removeRecursively());
        QVERIFY(b.apply());
        QVERIFY(QDir(data + "/Mods").removeRecursively() && QFile::link(b.inGame("Mods"), data + "/Mods"));
        QJsonObject record = QJsonDocument::fromJson(read(b.deployer.deploymentRecordPath("g"))).object();
        record.remove("outside");
        QVERIFY(write(b.deployer.deploymentRecordPath("g"), QJsonDocument(record).toJson()));
        QVERIFY(b.undo());
        QVERIFY(!QFileInfo(data + "/Mods").isSymLink());

        // A link to nowhere can't be used, and the game is left alone.
        QVERIFY(QFile::link("/nowhere/mods", data + "/Mods"));
        QVERIFY(!b.apply());
        QVERIFY2(b.error.contains(data + "/Mods"), qPrintable(b.error));
        QVERIFY(!QFileInfo::exists(b.inGame("Mods")));
        QCOMPARE(QFileInfo(data + "/Mods").symLinkTarget(), QString("/nowhere/mods"));
    }

    void earlyOverrideRecordsWaitForTheirGame() {
        ModBench b;
        b.game.protonPrefix = b.dir.filePath("pfx");
        const QString userReg = b.dir.filePath("pfx/user.reg"), recordPath = b.dir.filePath("pfx/modbox-overrides.json");
        const QByteArray before = "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\DllOverrides] 1\n\"mscoree\"=\"native\"\n";
        QVERIFY(write(userReg, before));
        QVERIFY(b.install("loader", {{"winhttp.dll", "x"}}));
        QVERIFY(b.apply("Default", true));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b"}));
        // As the first version wrote it, with no game's name.
        QVERIFY(write(recordPath, "{\"winhttp\": {\"set\": \"\\\"native,builtin\\\"\", \"previous\": \"\"}}"));

        // Another game in the same prefix comes and goes.
        QVERIFY(ProtonBridge::patchUserReg(userReg, "other", {"dinput8=n,b"}));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b", "dinput8=n,b"}));
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "other"));
        QVERIFY(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b"}));
        QVERIFY(!read(userReg).contains("dinput8"));

        QVERIFY(b.undo(true));
        QCOMPARE(read(userReg), before);
        QVERIFY(!QFileInfo::exists(recordPath));
    }

    void twoGamesInOnePrefixAtTheSameTime() {
        QTemporaryDir dir;
        const QString userReg = dir.filePath("pfx/user.reg");
        const QByteArray before = "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\DllOverrides] 1\n\"mscoree\"=\"native\"\n";
        QVERIFY(write(userReg, before));
        const QStringList dlls{"winhttp", "dinput8", "version", "dwmapi"};
        QAtomicInt failures;
        for (int round = 0; round < 25; ++round) {
            const auto all = [&](const std::function<bool(const QString &)> &change) {
                std::vector<std::thread> threads;
                for (const QString &dll : dlls)
                    threads.emplace_back([&, dll] { change(dll) ? 0 : failures.fetchAndAddRelaxed(1); });
                for (std::thread &thread : threads)
                    thread.join();
            };
            all([&](const QString &dll) { return ProtonBridge::patchUserReg(userReg, "game-" + dll, {dll + "=n,b"}); });
            QVERIFY2(ProtonBridge::isUserRegPatched(userReg, {"winhttp=n,b", "dinput8=n,b", "version=n,b", "dwmapi=n,b"}), read(userReg));
            all([&](const QString &dll) { return ProtonBridge::unpatchUserReg(userReg, "game-" + dll); });
            QCOMPARE(read(userReg), before);
        }
        QCOMPARE(int(failures), 0);
    }

    void aMissingModIsNamedAndAMovedDataFolderWorks() {
        ModBench b({{"a.txt", "original"}});
        QVERIFY(b.install("Cool mod", {{"a.txt", "modded"}}));
        QVERIFY(b.apply());
        const QString folder = b.mod("Cool-mod").stagingPath;
        QVERIFY(!folder.isEmpty());

        // Moved with the mods in the game, whose links now lead nowhere.
        QVERIFY(QDir().rename(b.dir.filePath("data"), b.dir.filePath("moved")));
        const Deployer moved(b.dir.filePath("moved"));
        DeployResult res = moved.deployProfile(b.game, "Default");
        QVERIFY2(res.ok && res.filesDeployed == 1, qPrintable(res.message));
        QCOMPARE(read(b.inGame("a.txt")), QByteArray("modded"));

        // A state with the absolute paths of the old place.
        const QString statePath = moved.stateFilePath("g");
        QJsonObject state = QJsonDocument::fromJson(read(statePath)).object();
        QVERIFY(!read(statePath).contains(b.dir.path().toUtf8()));
        QByteArray old = read(statePath);
        old.replace("\"staging/g/", "\"" + b.dir.filePath("data").toUtf8() + "/staging/g/");
        QVERIFY(old != read(statePath) && write(statePath, old));
        res = moved.deployProfile(b.game, "Default");
        QVERIFY2(res.ok && res.filesDeployed == 1, qPrintable(res.message));

        // Really gone: the mod is named and the game is whole.
        QVERIFY(QDir(b.dir.filePath("moved/staging/g")).removeRecursively());
        res = moved.deployProfile(b.game, "Default");
        QVERIFY(!res.ok);
        QVERIFY2(res.message.contains("Cool mod"), qPrintable(res.message));
        QCOMPARE(read(b.inGame("a.txt")), QByteArray("original"));
    }

    void aFullDiskIsSaidSoAtOnce() {
        // Stand-ins for the real tools. The second one would ask a question and wait.
        QTemporaryDir dir;
        const QByteArray path = qgetenv("PATH");
        const auto back = qScopeGuard([&] { qputenv("PATH", path); });
        QVERIFY(write(dir.filePath("bin/bsdtar"), "#!/bin/sh\necho 'x.bin: Write failed: No space left on device' >&2\nexit 1\n"));
        QVERIFY(write(dir.filePath("bin/unzip"), "#!/bin/sh\ntouch '" + dir.filePath("asked").toUtf8() + "'\nexit 1\n"));
        for (const char *tool : {"bin/bsdtar", "bin/unzip"})
            QVERIFY(QFile::setPermissions(dir.filePath(tool), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("PATH", QFile::encodeName(dir.filePath("bin")) + ":" + path);
        QVERIFY(write(dir.filePath("mod.zip"), zipWithName("a.txt")));
        QString err;
        QVERIFY(!Deployer::extractArchive(dir.filePath("mod.zip"), dir.filePath("out"), &err));
        QVERIFY2(err.contains("free space") && !err.contains('\n'), qPrintable(err));
        QVERIFY(!QFileInfo::exists(dir.filePath("asked")));

        // What they read from their input is nothing, not whatever Modbox was started from.
        QVERIFY(write(dir.filePath("bin/bsdtar"), "#!/bin/sh\nread answer && touch '" + dir.filePath("asked").toUtf8() + "'\nexit 1\n"));
        QElapsedTimer clock;
        clock.start();
        QVERIFY(!Deployer::extractArchive(dir.filePath("mod.zip"), dir.filePath("out"), &err));
        QVERIFY(clock.elapsed() < 10000);
        QCOMPARE(err, QString("mod.zip is damaged or isn't a mod archive. Download it again."));
    }

    void oddNamesArriveAndStayApart() {
        const QString stars = QString::fromUtf8("\xE2\x98\x85"), hearts = QString::fromUtf8("\xE2\x99\xA5");
        QVERIFY(Deployer::sanitizeModId(stars) != Deployer::sanitizeModId(hearts));
        QCOMPARE(Deployer::sanitizeModId(stars), Deployer::sanitizeModId(stars));
        QCOMPARE(Deployer::sanitizeModId("Cool mod_1.2"), QString("Cool-mod_1.2"));
        ModBench b;
        for (const QString &name : {stars, hearts, QString(240, 'x'), QString(240, 'x') + "y"}) {
            QVERIFY(write(b.dir.filePath("odd/" + name + ".dll"), name.toUtf8()));
            QVERIFY2(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("odd/" + name + ".dll"), {}, nullptr, &b.error), qPrintable(b.error));
        }
        QCOMPARE(b.deployer.loadState("g").findProfile("Default")->mods.size(), 4);
        QVERIFY2(b.apply(), qPrintable(b.error));
        QCOMPARE(read(b.inGame(stars + ".dll")), stars.toUtf8());
        QCOMPARE(read(b.inGame(hearts + ".dll")), hearts.toUtf8());

        // The name of a file from an old Windows program, in the zip format's own character set.
        QVERIFY(write(b.dir.filePath("old.zip"), zipWithName("Mods/caf\x82.lua")));
        QVERIFY(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("old.zip"), {}, nullptr, &b.error));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QVERIFY(QFileInfo::exists(b.inGame(QString::fromUtf8("Mods/caf\xC3\xA9.lua"))));
    }

    void aFilesNameGivesTheModsNameAndVersion() {
        const auto parse = [](const QString &stem) {
            const Deployer::FileName f = Deployer::readFileName(stem);
            return QStringList{f.name, f.version, f.nexusModId, f.id()};
        };
        // Downloaded by hand from Nexus, and once more by the browser
        QCOMPARE(parse("Cyber Engine Tweaks-107-1-39-2-1765432100"), (QStringList{"Cyber Engine Tweaks", "1.39.2", "107", "Cyber-Engine-Tweaks-107"}));
        QCOMPARE(parse("Cyber Engine Tweaks-107-1-39-2-1765432100 (1)"), (QStringList{"Cyber Engine Tweaks", "1.39.2", "107", "Cyber-Engine-Tweaks-107"}));
        QCOMPARE(parse("Unofficial Skyrim Special Edition Patch-266-4-3-6a-1736356458"),
                 (QStringList{"Unofficial Skyrim Special Edition Patch", "4.3.6a", "266", "Unofficial-Skyrim-Special-Edition-Patch-266"}));
        QCOMPARE(parse("Mod-2-Thing-107-v2-0-1700000000"), (QStringList{"Mod-2-Thing", "2.0", "107", "Mod-2-Thing-107"}));
        // The real Cyberpunk 2077 and Stardew Valley downloads from GitHub
        QCOMPARE(parse("cet_1_39_2"), (QStringList{"Cyber Engine Tweaks", "1.39.2", "", "cet"}));
        QCOMPARE(parse("red4ext-1.32.1"), (QStringList{"RED4ext", "1.32.1", "", "red4ext"}));
        QCOMPARE(parse("redscript-v1.0.5-windows"), (QStringList{"redscript", "1.0.5", "", "redscript"}));
        QCOMPARE(parse("let_there_be_flight_v0.4.18"), (QStringList{"let there be flight", "0.4.18", "", "let_there_be_flight"}));
        QCOMPARE(parse("BetterGameMenu.0.5.10"), (QStringList{"BetterGameMenu", "0.5.10", "", "BetterGameMenu"}));
        QCOMPARE(parse("SMAPI-4.5.2-installer"), (QStringList{"SMAPI", "4.5.2", "", "SMAPI"}));
        QCOMPARE(parse("Water 2.1"), (QStringList{"Water", "2.1", "", "Water"}));
        // Nothing that looks like a version stays part of the name
        QCOMPARE(parse("BG3SE-Updater-20261012"), (QStringList{"BG3SE-Updater-20261012", "", "", "BG3SE-Updater-20261012"}));
        QCOMPARE(parse("2077"), (QStringList{"2077", "", "", "2077"}));
        QCOMPARE(parse("Cool Mod"), (QStringList{"Cool Mod", "", "", "Cool-Mod"}));

        // A newer file replaces the one before, also one added before the id lost its version.
        ModBench b;
        for (const char *name : {"red4ext-1.31.0", "red4ext-1.32.1"}) {
            QVERIFY(write(b.dir.filePath(QString("in/%1/red4ext/RED4ext.dll").arg(name)), name));
            QVERIFY(zip(b.dir.filePath(QString("in/") + name), b.dir.filePath(QString(name) + ".zip")));
        }
        QVERIFY(write(b.dir.filePath("data/state/g.json"),
                      R"({"gameId":"g","activeProfile":"Default","profiles":[{"name":"Default","mods":[{"id":"red4ext-1.30.0","name":"red4ext-1.30.0",)"
                      R"("version":"1.0.0","source":"local","enabled":true,"priority":10,"files":[]}]}]})"));
        ModEntry mod;
        QVERIFY2(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("red4ext-1.31.0.zip"), {}, &mod, &b.error), qPrintable(b.error));
        QCOMPARE(mod.id, QString("red4ext-1.30.0"));
        QCOMPARE(mod.name, QString("RED4ext"));
        QCOMPARE(mod.version, QString("1.31.0"));
        QVERIFY2(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("red4ext-1.32.1.zip"), {}, &mod, &b.error), qPrintable(b.error));
        const GameModState state = b.deployer.loadState("g");
        const ProfileEntry *pack = state.findProfile("Default");
        QCOMPARE(pack->mods.size(), 1);
        QCOMPARE(pack->mods.first().version, QString("1.32.1"));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QCOMPARE(read(b.inGame("red4ext/RED4ext.dll")), QByteArray("red4ext-1.32.1"));

        // What the mod says about itself counts for more than its file's name.
        QVERIFY(write(b.dir.filePath("ts/Cool-9.9.9/manifest.json"), R"({"name":"Cool","version_number":"1.2.3"})"));
        QVERIFY(write(b.dir.filePath("ts/Cool-9.9.9/plugins/cool.dll"), "x"));
        QVERIFY(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("ts/Cool-9.9.9"), {}, &mod, &b.error));
        QCOMPARE(mod.version, QString("1.2.3"));
    }

    void whatAManifestSaysIsPlainText() {
        ModBench b;
        const QByteArray manifest = "{\"name\": \"<img src=http://x/y.png>\\u001b]0;owned\\u0007\\u001b[31mCool\\u202e Mod\", \"version_number\": \"1.2<b>\\n3\", \"description\": \""
                                    + QByteArray(3000, 'd') + "\", \"dependencies\": [\"a\\nb\"]}";
        QVERIFY(write(b.dir.filePath("m/manifest.json"), manifest));
        QVERIFY(write(b.dir.filePath("m/a.dll"), "a"));
        ModEntry mod;
        QVERIFY(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("m"), {}, &mod, &b.error));
        QCOMPARE(mod.name, QString("Cool Mod"));
        QCOMPARE(mod.version, QString("1.2 3"));
        QCOMPARE(mod.description.size(), 500);
        QCOMPARE(mod.dependencies, QStringList{"a b"});
        ModEntry hint;
        hint.name = QString(300, 'n');
        hint.version = QString(300, '1');
        QVERIFY(write(b.dir.filePath("plain/a.dll"), "a"));
        QVERIFY(b.deployer.installFromPath(b.game, "Default", b.dir.filePath("plain"), hint, &mod, &b.error));
        QVERIFY(mod.name.size() == 100 && mod.version.size() == 40);
    }

    void anArchiveCannotFillTheDiskOrHideALink() {
        QTemporaryDir dir;
        QFile zeros(dir.filePath("bomb/zeros.bin"));
        QVERIFY(QDir().mkpath(dir.filePath("bomb")) && zeros.open(QIODevice::WriteOnly) && zeros.resize(120 << 20));
        zeros.close();
        QVERIFY(zip(dir.filePath("bomb"), dir.filePath("bomb.zip")));
        QString err;
        QVERIFY(!Deployer::extractArchive(dir.filePath("bomb.zip"), dir.filePath("out1"), &err));
        QVERIFY2(err.contains("far more"), qPrintable(err));

        // A folder nobody may open, with a link in it.
        QVERIFY(write(dir.filePath("hidden.mtree"), "#mtree\nshut type=dir mode=0000\nshut/secret.txt type=link link=/etc/passwd\n"
                                                    "b.txt type=file mode=0644 contents=" + dir.filePath("bomb.zip").toUtf8() + "\n"));
        QCOMPARE(QProcess::execute("bsdtar", {"-cf", dir.filePath("hidden.tar"), "@" + dir.filePath("hidden.mtree")}), 0);
        QVERIFY2(Deployer::extractArchive(dir.filePath("hidden.tar"), dir.filePath("out2"), &err), qPrintable(err));
        QVERIFY(QFileInfo(dir.filePath("out2/shut")).isReadable());
        QVERIFY(!QFileInfo(dir.filePath("out2/shut/secret.txt")).isSymLink());
        QVERIFY(QFileInfo::exists(dir.filePath("out2/shut/b.txt")));
    }

    void onlyRealArchivesAreUnpacked() {
        ModBench b;
        QVERIFY(write(b.dir.filePath("cool/plugins/cool.dll"), QByteArray(300000, 'c')));
        QVERIFY(write(b.dir.filePath("cool/manifest.json"), "{\"name\": \"Cool\"}"));
        const auto pack = [&](const QString &name, const QStringList &options) {
            return QProcess::execute("bsdtar", options + QStringList{"-cf", b.dir.filePath(name), "-C", b.dir.filePath("cool"), "plugins", "manifest.json"}) == 0;
        };
        QVERIFY(pack("bsd.7z", {"--format", "7zip"}));
        QVERIFY(pack("new.tar.zst", {"--zstd"}));
        QVERIFY(pack("new.tar.gz", {"-z", "--format", "gnutar"}));
        QVERIFY(pack("old.tar", {"--format", "v7tar"}));
        QVERIFY(pack("plain.zip", {"--format", "zip"}));
        QStringList archives{"bsd.7z", "new.tar.zst", "new.tar.gz", "old.tar", "plain.zip"};
        // The program most people pack with, where it is installed.
        if (!QStandardPaths::findExecutable("7z").isEmpty()) {
            QCOMPARE(QProcess::execute("7z", {"a", "-bso0", "-bsp0", b.dir.filePath("seven.7z"), b.dir.filePath("cool/plugins"), b.dir.filePath("cool/manifest.json")}), 0);
            archives << "seven.7z";
        }
        for (const QString &name : std::as_const(archives)) {
            const QString out = b.dir.filePath("out-" + name);
            QVERIFY2(Deployer::extractArchive(b.dir.filePath(name), out, &b.error), qPrintable(name + ": " + b.error));
            QCOMPARE(read(out + "/plugins/cool.dll"), QByteArray(300000, 'c'));
        }

        // A list that names a file on this PC as its content, also compressed and without its first line.
        QVERIFY(write(b.dir.filePath("private.txt"), "top secret"));
        const QByteArray entry = "./plugins type=dir mode=0755\n./plugins/key.txt type=file mode=0644 size=10 contents=" + b.dir.filePath("private.txt").toUtf8() + "\n";
        QVERIFY(write(b.dir.filePath("list.zip"), "#mtree\n" + entry));
        QVERIFY(write(b.dir.filePath("bare.zip"), entry));
        QVERIFY(write(b.dir.filePath("list"), "#mtree\n" + entry));
        QCOMPARE(QProcess::execute("gzip", {b.dir.filePath("list")}), 0);
        QVERIFY(QFile::rename(b.dir.filePath("list.gz"), b.dir.filePath("list.tar.gz")));
        for (const char *name : {"list.zip", "bare.zip", "list.tar.gz"}) {
            QVERIFY2(!b.deployer.installFromPath(b.game, "Default", b.dir.filePath(name), {}, nullptr, &b.error), name);
            QVERIFY2(b.error.contains("isn't a mod archive"), qPrintable(b.error));
        }
        QVERIFY(b.holding("top secret").isEmpty());
    }

    void modsStayInsideTheGameFolder() {
        ModBench b;
        const QString outside = b.dir.filePath("outside");
        QVERIFY(write(outside + "/notes.txt", "mine"));
        QVERIFY(QFile::link(outside, b.inGame("Docs")));
        QVERIFY(b.install("m", {{"Docs/notes.txt", "modded"}, {"a.txt", "a"}}));
        QVERIFY(!b.apply());
        QVERIFY2(b.error.contains("Docs"), qPrintable(b.error));
        QCOMPARE(read(outside + "/notes.txt"), QByteArray("mine"));
        QVERIFY(!QFileInfo(outside + "/notes.txt").isSymLink());
        QVERIFY(!QFileInfo(b.inGame("a.txt")).isSymLink());
        QVERIFY(b.deployer.removeMod("g", "Default", "m"));

        // Mod folders are fine: people keep them on another drive. What is in them is checked again.
        QVERIFY(QDir().mkpath(b.dir.filePath("drive2/plugins")) && QDir().mkpath(b.inGame("BepInEx")));
        QVERIFY(QFile::link(b.dir.filePath("drive2/plugins"), b.inGame("BepInEx/plugins")));
        QVERIFY(b.install("ok", {{"BepInEx/plugins/ok.dll", "ok"}}));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QCOMPARE(read(b.dir.filePath("drive2/plugins/ok.dll")), QByteArray("ok"));
        QVERIFY(b.undo());
        QVERIFY(QDir(b.dir.filePath("drive2/plugins")).isEmpty());
        QVERIFY(QFile::link(outside, b.dir.filePath("drive2/plugins/deep")));
        QVERIFY(b.install("ok", {{"BepInEx/plugins/deep/notes.txt", "modded"}}, "2.0.0"));
        QVERIFY(!b.apply());
        QCOMPARE(read(outside + "/notes.txt"), QByteArray("mine"));

        // A link that stays inside the game is the game's own business.
        QVERIFY(b.deployer.removeMod("g", "Default", "ok"));
        QVERIFY(QDir().mkpath(b.inGame("real")) && QFile::link("real", b.inGame("alias")));
        QVERIFY(b.install("inside", {{"alias/x.txt", "x"}}));
        QVERIFY2(b.apply(), qPrintable(b.error));
        QCOMPARE(read(b.inGame("real/x.txt")), QByteArray("x"));
    }

    void thingsThatAreNoModAreRefusedWithAHint() {
        ModBench b;
        const auto refused = [&](const QString &name, const QByteArray &content) {
            b.error.clear();
            return write(b.dir.filePath("in/" + name), content)
                   && !b.deployer.installFromPath(b.game, "Default", b.dir.filePath("in/" + name), {}, nullptr, &b.error) && !b.error.contains('\n');
        };
        for (const char *name : {"mod.zip", "mod.dll", "mod.ini"})
            QVERIFY2(refused(name, "\xEF\xBB\xBF \n<!DOCTYPE HTML><html>") && b.error.contains("web page"), qPrintable(b.error));
        for (const char *name : {"shot.PNG", "clip.mp4", "guide.pdf", "readme.txt"})
            QVERIFY2(refused(name, "x") && b.error.contains(name), qPrintable(b.error));
        for (const char *name : {"a.modbox.zip", "a.modbox.json", "a.r2z"})
            QVERIFY2(refused(name, "x") && b.error.contains("Import pack"), qPrintable(b.error));
        for (const char *list : {"modbox-pack.json", "export.r2x"}) {
            QVERIFY(write(b.dir.filePath("pack/" + QString(list)), "{}"));
            QVERIFY(zip(b.dir.filePath("pack"), b.dir.filePath("plain.zip")));
            QVERIFY(!b.deployer.installFromPath(b.game, "Default", b.dir.filePath("plain.zip"), {}, nullptr, &b.error));
            QVERIFY2(b.error.contains("Import pack"), qPrintable(b.error));
            QVERIFY(QDir(b.dir.filePath("pack")).removeRecursively());
        }
        QVERIFY(refused("broken.zip", "PK not really"));
        QCOMPARE(b.error, QString("broken.zip is damaged or isn't a mod archive. Download it again."));
        QVERIFY(b.deployer.loadState("g").findProfile("Default")->mods.isEmpty());

        for (const char *name : {"a.dll", "a.asi", "a.pak", "a.utoc", "a.sig", "a.lua", "a.esp", "a.ba2", "a.jar", "a.ini", "a.json", "a.archive"})
            QVERIFY2(!refused(name, "x") && b.error.isEmpty(), qPrintable(b.error));
        b.game.loaderType = "Recomp";
        for (const char *name : {"b.rtz", "b.nrm"})
            QVERIFY2(!refused(name, "x") && b.error.isEmpty(), qPrintable(b.error));
    }

    void saysWhatProtonNeeds() {
        ModBench b;
        const auto report = [&] { return ProtonBridge::inspect(b.game, *b.deployer.loadState("g").findProfile("Default"), b.deployer.dataRoot(), b.dir.path()); };
        QVERIFY(report().summary.contains("without Proton"));
        QVERIFY(write(b.inGame("Game.exe"), "MZ")); // A Windows game that never ran has no prefix yet.
        QCOMPARE(report().summary, QString("Start the game once so Proton can set it up."));

        b.game.loaderType = "BepInEx";
        b.game.protonPrefix = b.dir.filePath("pfx");
        const QString userReg = b.dir.filePath("pfx/user.reg");
        QVERIFY(write(userReg, "WINE REGISTRY Version 2\n"));
        QVERIFY(b.install("loader", {{"winhttp.dll", "x"}, {"doorstop_config.ini", "[General]"}}));
        QCOMPARE(report().summary, QString("Click Wire Proton below."));
        QVERIFY(b.apply("Default", true));
        QCOMPARE(report().summary, QString("Proton is set up for mods."));

        // The loader that Modbox linked is no reason to keep the override once it is off.
        QVERIFY(b.deployer.setModEnabled("g", "Default", "loader", false));
        QVERIFY(QFileInfo(b.inGame("winhttp.dll")).isSymLink());
        QVERIFY(report().effectiveOverrides.isEmpty());
        QVERIFY(b.apply("Default", true));
        QVERIFY(!read(userReg).contains("winhttp"));
        QVERIFY(write(b.inGame("winhttp.dll"), "put in by hand"));
        QCOMPARE(report().effectiveOverrides, QStringList{"winhttp=n,b"});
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
        QVERIFY(ProtonBridge::unpatchUserReg(userReg, "one", nullptr, {"winhttp=n,b"}));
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

        // A Linux build can still be called .exe, and gets the Linux loader.
        const QString native = dir.filePath("native");
        QVERIFY(write(native + "/Game.exe", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(write(native + "/Game_Data/x", "x"));
        QVERIFY(GameDiscovery::inspectUnity(native).nativeLinux);
        const UnityBuild linuxMono = GameDiscovery::inspectUnity(native);
        QCOMPARE(linuxMono.executable, QString("Game.exe"));
        QVERIFY(StoreClient::bepInExFor(linuxMono).downloadUrl.endsWith("BepInEx_linux_x64_5.4.23.6.zip"));
        // A pack from Thunderstore keeps its name, so mods that need it find it.
        const StorePackage swapped = StoreClient::installable(package("denikson-BepInExPack_Valheim"), linuxMono);
        QCOMPARE(swapped.fullName, QString("denikson-BepInExPack_Valheim"));
        QVERIFY(swapped.downloadUrl.contains("linux"));
        QVERIFY(write(native + "/GameAssembly.so", "x"));
        QVERIFY(StoreClient::bepInExFor(GameDiscovery::inspectUnity(native)).fullName.isEmpty()); // IL2CPP crashes there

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
        QVERIFY(StoreClient::isSupportedLoader(StoreClient::loaderFamily("NotNet-GDWeave")));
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
        QVERIFY2(backend.statusMessage().contains("launch option"), qPrintable(backend.statusMessage()));
        backend.selectGameById("custom-zulu");
        QCOMPARE(backend.setupStep(), QString("launchOption"));
        QCOMPARE(backend.protonReport().value("launchOption").toString(), QString("WINEDLLOVERRIDES=\"winhttp=n,b\""));
        backend.confirmLaunchOption();
        QVERIFY(backend.modSetupReady());

        // A failed download stays a failure and leaves the setup button there to retry.
        backend.selectGameById("custom-beta");
        backend.runOneClickSetup();
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().startsWith("Couldn't download BepInExPack"), qPrintable(backend.statusMessage()));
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
        QString err;
        PackContents pack;
        QVERIFY2(PackSync::readPack(game, dir.filePath("evil.modbox.zip"), deployer.dataRoot(), &pack, &err), qPrintable(err));
        QVERIFY(pack.mods.isEmpty());
        QCOMPARE(pack.unavailable, QStringList{"x"});
        QVERIFY(!PackSync::refusal(game, pack, deployer.dataRoot()).isEmpty());
    }

    // Written by r2modman's js-yaml and Gale's serde_yaml, so this is what friends really send.
    void readsTheYamlOtherModManagersWrite() {
        bool ok = false;
        const QVariantMap r2 = parseYaml(
            "profileName: >-\n"
            "  Friday night with a very long name that goes past eighty columns: yes, really\n"
            "  it does\n"
            "mods:\n"
            "  - name: BepInEx-BepInExPack\n    version:\n      major: 5\n      minor: 4\n      patch: 2304\n    enabled: true\n"
            "  - name: x753-More_Suits\n    version:\n      major: 1\n      minor: 5\n      patch: 3\n    enabled: false\n", &ok).toMap();
        QVERIFY(ok);
        QCOMPARE(r2.value("profileName").toString(),
                 QString("Friday night with a very long name that goes past eighty columns: yes, really it does"));
        QCOMPARE(r2.value("mods").toList().size(), 2);
        QCOMPARE(r2.value("mods").toList()[1].toMap().value("version").toMap().value("patch").toString(), QString("3"));
        QCOMPARE(r2.value("mods").toList()[1].toMap().value("enabled").toString(), QString("false"));

        const QVariantMap gale = parseYaml(
            "profileName: 'No: #1 ''pack'''\n"
            "mods:\n- name: BepInEx-BepInExPack\n  version:\n    major: 5\n    minor: 4\n    patch: 2304\n"
            "  enabled: true\n  source: thunderstore\n"
            "community: lethal-company\nignoredUpdates: []\nignoredPackageUpdates:\n"
            "- 2f5c1a52-0000-4000-8000-000000000000\nexcludedFiles:\n- BepInEx/config/secret.cfg\n", &ok).toMap();
        QVERIFY(ok);
        QCOMPARE(gale.value("profileName").toString(), QString("No: #1 'pack'"));
        QCOMPARE(gale.value("community").toString(), QString("lethal-company"));
        QCOMPARE(gale.value("mods").toList()[0].toMap().value("version").toMap().value("patch").toString(), QString("2304"));
        QCOMPARE(gale.value("ignoredUpdates").toList().size(), 0);
        QCOMPARE(gale.value("excludedFiles").toList().size(), 1);

        const QVariantMap flow = parseYaml(
            "{\"mods\": [{name: A-B, versionNumber: {major: 1, minor: 0, patch: 2}}], profileName: \"t\\u00e9st\"}", &ok).toMap();
        QVERIFY(ok);
        QCOMPARE(flow.value("profileName").toString(), QString::fromUtf8("t\xc3\xa9st"));
        QCOMPARE(flow.value("mods").toList()[0].toMap().value("versionNumber").toMap().value("patch").toString(), QString("2"));

        const QVariantMap block = parseYaml("a: |-\n  one\n  two\nb: 3\n", &ok).toMap();
        QVERIFY(ok);
        QCOMPARE(block.value("a").toString(), QString("one\ntwo"));
        QCOMPARE(block.value("b").toString(), QString("3"));

        for (const QString &name : {QString("a \"b\" \\ c: #d"), QString("- x"), QString("tab\tand\nline")})
            QCOMPARE(parseYaml("n: " + quoteYaml(name)).toMap().value("n").toString(), name);
        parseYaml("a: \"never closed", &ok);
        QVERIFY(!ok);
        parseYaml(QString("[").repeated(100000), &ok);
        QVERIFY(!ok);
        parseYaml(QString("- ").repeated(100000), &ok);
        QVERIFY(!ok);
    }

    void thunderstoreVersionsAreReadStrictly() {
        QString owner, name, version;
        QVERIFY(PackSync::parseThunderstoreRef("F-tank-Some_Mod-1.22.333", &owner, &name, &version));
        QCOMPARE(owner, QString("F-tank"));
        QCOMPARE(name, QString("Some_Mod"));
        QCOMPARE(version, QString("1.22.333"));
        for (const char *bad : {"Name-1.2.3", "A-B-1.2", "A-B-1.2.3.4", "A-B-1.2.x", "A/..-B-1.2.3", "A-B/../../x-1.2.3", "A-B-1.2.3\n",
                                "A-B-1.2.3?x=1", "-B-1.2.3", "A-B-01234567890.2.3", "A-B%2f-1.2.3", "http://evil/A-B-1.2.3", ""})
            QVERIFY2(!PackSync::parseThunderstoreRef(bad, &owner, &name, &version), bad);
    }

    // A friend's pack made by r2modman, imported while looking at another game.
    void profileCodesInstallEveryMod() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        QVERIFY(store.add("BepInEx-BepInExPack-5.4.2304", {{"BepInExPack/winhttp.dll", "x"}, {"BepInExPack/BepInEx/core/BepInEx.dll", "x"}}));
        QVERIFY(store.add("x753-More_Suits-1.5.3", {{"BepInEx/plugins/suits.dll", "1.5.3"}, {"manifest.json", "{\"description\":\"Suits\"}"}}));
        QVERIFY(store.add("F-tank-Data_Mod-1.0.0", {{"plugins/data.dll", "x"}, {"plugins/data.json", "{}"}, {"plugins/same.json", "{}"}}));
        store.flaky << "/package/download/F-tank/Data_Mod/1.0.0/"; // Fails once, then works

        const QString pack = dir.filePath("r2");
        QVERIFY(write(pack + "/export.r2x",
                      "profileName: Friday\nmods:\n"
                      "  - name: BepInEx-BepInExPack\n    version:\n      major: 5\n      minor: 4\n      patch: 2304\n    enabled: true\n"
                      "  - name: x753-More_Suits\n    enabled: false\n    versionNumber:\n      patch: 3\n      minor: 5\n      major: 1\n"
                      "  - name: Gone-Missing_Mod\n    version:\n      major: 9\n      minor: 9\n      patch: 9\n    enabled: true\n"
                      "  - name: ../../evil\n    version:\n      major: 1\n      minor: 0\n      patch: 0\n    enabled: true\n"
                      "  - name: F-tank-Data_Mod\n    version:\n      major: 1\n      minor: 0\n      patch: 0\n    enabled: true\n"));
        QVERIFY(write(pack + "/config/some.mod.cfg", "Volume = 7"));
        QVERIFY(write(pack + "/config/run.bat", "evil"));
        QVERIFY(write(pack + "/config/fake.dll", "evil"));
        QVERIFY(write(pack + "/doorstop_config.ini", "target_assembly=evil.dll"));
        QVERIFY(write(pack + "/Alpha_Data/boot.txt", "evil"));
        QVERIFY(write(pack + "/BepInEx/plugins/F-tank-Data_Mod/data.json", "{\"edited\":1}"));
        QVERIFY(write(pack + "/BepInEx/plugins/F-tank-Data_Mod/same.json", "{}"));
        QVERIFY(zip(pack, dir.filePath("friday.r2z")));

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        for (const QString name : {"Alpha", "Beta"})
            QVERIFY(QDir().mkpath(dir.filePath("games/" + name)));
        Backend backend(paths, dir.filePath("data"), true);
        backend.setThunderstoreUrl(store.url());
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("games/Alpha"), "BepInEx", "alpha", "", ""));
        QVERIFY(backend.addCustomGame("Beta", dir.filePath("games/Beta"), "BepInEx", "beta", "", ""));
        backend.selectGameById("custom-alpha");
        Deployer deployer(dir.filePath("data"));
        QVERIFY(deployer.createProfile("custom-alpha", "Friday"));
        QVERIFY(deployer.setActiveProfile("custom-alpha", "Default"));

        store.code = "#r2modman\n" + contents(dir.filePath("friday.r2z")).toBase64();
        QStringList progress;
        connect(&backend, &Backend::statusChanged, this, [&] { progress << backend.statusMessage(); });
        backend.importR2ModmanCode("0187A2B4-5c6d-7e8f-9a0b-1c2d3e4f5a6b");
        QVERIFY(backend.busy());
        backend.selectGameById("custom-beta");
        QTRY_VERIFY(!backend.busy());

        QVERIFY(store.asked.contains("/api/experimental/legacyprofile/get/0187a2b4-5c6d-7e8f-9a0b-1c2d3e4f5a6b/"));
        QVERIFY2(progress.contains("Downloading More_Suits (2 of 4)..."), qPrintable(progress.join('\n')));
        QCOMPARE(backend.selectedGameId(), QString("custom-beta"));
        QCOMPARE(deployer.loadState("custom-beta").profiles.size(), 2);

        // A second pack called Friday, every mod at the listed version, the broken ones named.
        const GameModState state = deployer.loadState("custom-alpha");
        QVERIFY(state.findProfile("Friday")->mods.isEmpty());
        QCOMPARE(state.activeProfile, QString("Friday 2"));
        const QList<ModEntry> mods = state.findProfile("Friday 2")->mods;
        QCOMPARE(mods.size(), 4);
        QCOMPARE(mods[0].id, QString("BepInEx-BepInExPack"));
        QCOMPARE(mods[1].id, QString("x753-More_Suits"));
        QCOMPARE(mods[1].version, QString("1.5.3"));
        QCOMPARE(mods[1].description, QString("Suits"));
        QCOMPARE(mods[1].source, QString("thunderstore"));
        QVERIFY(!mods[1].enabled);
        QCOMPARE(mods[2].id, QString("F-tank-Data_Mod"));
        QVERIFY2(backend.statusMessage().contains("3 of 5 mods"), qPrintable(backend.statusMessage()));
        QVERIFY(backend.statusMessage().contains("Missing_Mod"));
        QVERIFY(backend.statusMessage().contains("../../evil"));
        QVERIFY(backend.statusError());

        // Settings are one entry of their own, and only settings: no programs, nothing outside the mod folders.
        QVERIFY(mods[3].id.startsWith(Deployer::packSettingsPrefix()));
        QCOMPARE(mods[3].files, (QStringList{"BepInEx/config/some.mod.cfg", "BepInEx/plugins/data.json"}));
        const QString alpha = dir.filePath("games/Alpha");
        QCOMPARE(contents(alpha + "/BepInEx/config/some.mod.cfg"), QByteArray("Volume = 7"));
        QCOMPARE(contents(alpha + "/BepInEx/plugins/data.json"), QByteArray("{\"edited\":1}"));
        QVERIFY(QFileInfo::exists(alpha + "/winhttp.dll"));
        QVERIFY(!QFileInfo::exists(alpha + "/BepInEx/plugins/suits.dll"));
        QVERIFY(QDir(dir.filePath("games/Beta")).isEmpty());
        // No leftovers of the downloads or the unpacked pack.
        QVERIFY(QDir(dir.filePath("data/downloads")).isEmpty());
        QVERIFY(QDir(dir.filePath("data")).entryList({"pack-*", "code-*"}, QDir::AllEntries).isEmpty());

        // Taking the settings out again is like removing any mod.
        backend.selectGameById("custom-alpha");
        QCOMPARE(backend.currentGame().value("enabledModCount").toInt(), 2);
        QCOMPARE(backend.currentGame().value("totalModCount").toInt(), 3);
        backend.removeMod(mods[3].id);
        QVERIFY(!QFileInfo::exists(alpha + "/BepInEx/config/some.mod.cfg"));
        QCOMPARE(contents(alpha + "/BepInEx/plugins/data.json"), QByteArray("{}"));
    }

    void packsForOtherGamesAreRefused() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        QVERIFY(QDir().mkpath(dir.filePath("games/Alpha")));
        QVERIFY(write(dir.filePath("data/cache/thunderstore-communities.json"), "[{\"identifier\":\"valheim\",\"name\":\"Valheim\"}]"));
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"), "[{\"full_name\":\"Me-AlphaMod\"},{\"full_name\":\"BepInEx-BepInExPack\"}]"));
        Backend backend(paths, dir.filePath("data"), true);
        backend.setThunderstoreUrl(store.url());
        backend.loadThunderstoreCommunities();
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("games/Alpha"), "BepInEx", "alpha", "", ""));
        const auto drop = [&](const QByteArray &yaml) {
            QDir(dir.filePath("p")).removeRecursively();
            if (!write(dir.filePath("p/export.r2x"), yaml) || !zip(dir.filePath("p"), dir.filePath("p.r2z")))
                return QString("broken fixture");
            backend.clearStatus();
            backend.handleDroppedUrls({QUrl::fromLocalFile(dir.filePath("p.r2z"))});
            return backend.statusError() && !backend.busy() ? backend.statusMessage() : "accepted: " + backend.statusMessage();
        };
        const QByteArray v1 = "\n  version: {major: 1, minor: 0, patch: 0}\n  enabled: true\n";
        // Gale names the game; r2modman doesn't, but none of the mods being in the catalog gives it away.
        QCOMPARE(drop("profileName: V\ncommunity: valheim\nmods:\n- name: Me-AlphaMod" + v1), QString("This pack is for Valheim, not Alpha."));
        QVERIFY(drop("profileName: V\nmods:\n- name: BepInEx-BepInExPack" + v1 + "- name: Odin-Horn" + v1).startsWith("None of these mods are for Alpha."));
        QVERIFY(drop("profileName: V\nmods:\n- name: northstar-Northstar" + v1).contains("can't install yet"));
        QCOMPARE(drop("profileName: V\nmods: []\n"), QString("There are no mods in this pack."));
        QVERIFY(drop("not: [a list").contains("can't be read"));
        QCOMPARE(Deployer(dir.filePath("data")).loadState("custom-alpha").profiles.size(), 2);
        QVERIFY(store.asked.isEmpty());

        // Every download failing leaves no empty pack behind.
        QVERIFY(drop("profileName: V\nmods:\n- name: Me-AlphaMod" + v1).startsWith("accepted"));
        QTRY_VERIFY(!backend.busy());
        QVERIFY2(backend.statusMessage().startsWith("None of the mods in this pack could be installed: AlphaMod."), qPrintable(backend.statusMessage()));
        QCOMPARE(Deployer(dir.filePath("data")).loadState("custom-alpha").profiles.size(), 2);
        QCOMPARE(backend.activeProfile(), QString("Default"));

        backend.importR2ModmanCode("hello");
        QVERIFY2(backend.statusMessage().startsWith("That isn't a profile code."), qPrintable(backend.statusMessage()));
        backend.importR2ModmanCode("0187a2b4-5c6d-7e8f-9a0b-1c2d3e4f5a6b");
        QTRY_VERIFY(!backend.busy());
        QVERIFY2(backend.statusMessage().startsWith("Thunderstore doesn't know that code."), qPrintable(backend.statusMessage()));
        backend.importR2ModmanCode("#r2modman\nthis is !! not base64");
        QVERIFY2(backend.statusMessage().startsWith("That profile code is damaged."), qPrintable(backend.statusMessage()));
    }

    void modboxPacksDownloadWhatTheyDontCarry() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.title = "G";
        game.installPath = dir.filePath("game");
        game.loaderType = "BepInEx";
        game.thunderstoreSlug = "g";
        QVERIFY(write(game.installPath + "/BepInEx/config/Me.cfg", "Speed = 9"));
        QVERIFY(write(game.installPath + "/BepInEx/config/evil.exe", "x"));
        Deployer deployer(dir.filePath("data"));
        QVERIFY(write(dir.filePath("local/plugins/mine.dll"), "mine"));
        ModEntry mine;
        mine.id = "Mine";
        mine.name = "My own mod";
        mine.source = "url";
        mine.sourceRef = "https://user:pw@files.example/mine.zip?user_id=42&md5=secret";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("local"), mine));
        ModEntry listed;
        listed.id = "Me-Listed";
        listed.version = "2.0.1";
        listed.source = "thunderstore";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("local"), listed));
        QVERIFY(deployer.setModEnabled("g", "Default", "Me-Listed", false));
        const ProfileEntry profile = *deployer.loadState("g").findProfile("Default");

        // The bundle restores everything without the network; nothing in it names this PC or account.
        QString err;
        const QString bundle = dir.filePath("out.modbox.zip"), list = dir.filePath("out.modbox.json");
        QVERIFY2(PackSync::exportUniversalBundleZip(game, profile, deployer, bundle, &err), qPrintable(err));
        QVERIFY(PackSync::exportSnapshotJson(game, profile, list));
        for (const QByteArray &secret : {QByteArray("secret"), QByteArray("user"), dir.path().toUtf8()})
            QVERIFY2(!contents(list).contains(secret), secret);
        PackContents pack;
        PackInstall install;
        QVERIFY2(PackSync::readPack(game, bundle, deployer.dataRoot(), &pack, &err), qPrintable(err));
        QCOMPARE(pack.settings.keys(), QStringList{"BepInEx/config/Me.cfg"});
        QVERIFY(PackSync::installPack(game, "", pack, deployer, &install));
        QCOMPARE(install.profileName, QString("Imported")); // "Default" is Modbox's own
        QCOMPARE(install.installed, 2);
        QVERIFY(install.downloads.isEmpty());
        QCOMPARE(PackSync::finishPack(game, install.profileName, pack, deployer), 1);
        const ProfileEntry restored = *deployer.loadState("g").findProfile("Imported");
        QCOMPARE(restored.mods.size(), 3);
        QVERIFY(restored.mods[0].enabled && !restored.mods[1].enabled);

        // Settings that came with a pack travel on as settings, not as a mod.
        QVERIFY(PackSync::exportUniversalBundleZip(game, restored, deployer, bundle));
        QVERIFY(PackSync::readPack(game, bundle, deployer.dataRoot(), &pack));
        QCOMPARE(pack.mods.size(), 2);
        QCOMPARE(pack.settings.size(), 1);

        // The plain list downloads what Thunderstore has and names what it can't.
        QVERIFY2(PackSync::readPack(game, list, deployer.dataRoot(), &pack, &err, "http://store"), qPrintable(err));
        QCOMPARE(pack.mods.size(), 1);
        QCOMPARE(pack.mods[0].pkg.downloadUrl, QString("http://store/package/download/Me/Listed/2.0.1/"));
        QCOMPARE(pack.unavailable, QStringList{"My own mod"});

        // Paths, links and overrides in a list from elsewhere are not believed.
        QVERIFY(write(dir.filePath("bad.modbox.json"),
                      "{\"profile\":\"<img src=x>Vanilla\",\"dllOverrides\":[\"winhttp=n,b\",\"x=n;rm -rf ~\",\"a\\\"b=n\"],\"mods\":["
                      "{\"id\":\"Me-Listed\",\"version\":\"2.0.1\",\"source\":\"thunderstore\",\"stagingPath\":\"/etc\",\"files\":[\"../../x\"]},"
                      "{\"id\":\"Own-Url\",\"name\":\"Own\",\"version\":\"1.0.0\",\"source\":\"url\",\"sourceRef\":\"http://evil/x.zip\"}]}"));
        QVERIFY(PackSync::readPack(game, dir.filePath("bad.modbox.json"), deployer.dataRoot(), &pack));
        QCOMPARE(pack.dllOverrides, QStringList{"winhttp=n,b"});
        QCOMPARE(pack.profileName, QString("Vanilla"));
        QCOMPARE(pack.mods.size(), 1);
        QVERIFY(pack.mods[0].mod.stagingPath.isEmpty() && pack.mods[0].mod.files.isEmpty());
        QCOMPARE(pack.unavailable, QStringList{"Own"});
    }

    void codesOnlyListWhatThunderstoreHas() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "pal";
        game.title = "Pal";
        game.installPath = dir.filePath("game");
        game.loaderType = "UnrealPak";
        QVERIFY(QDir().mkpath(game.installPath + "/Pal/Content/Paks"));
        QVERIFY(QDir().mkpath(game.installPath + "/Pal/Binaries/Win64"));
        QVERIFY(write(game.installPath + "/BepInEx/config/a.cfg", "A = 1"));
        ProfileEntry profile;
        profile.name = "It's \"ours\": #1";
        const auto add = [&](const QString &id, const QString &version, const QString &source, bool enabled = true) {
            ModEntry m;
            m.id = id;
            m.name = id.section('-', -1);
            m.version = version;
            m.source = source;
            m.enabled = enabled;
            m.priority = int(profile.mods.size()) * 10;
            profile.mods << m;
        };
        add("Thunderstore-unreal_shimloader", "4.0.0", "url");
        add("Zurr-PalPod", "1.0.2", "thunderstore", false);
        add("nexus-palworld-12", "1.0.0", "nexus");
        add("My-LocalMod", "1.0.0", "local");

        QString err;
        QStringList leftOut;
        QVERIFY(PackSync::encodeR2ModmanPayload(game, profile, &leftOut, &err).isEmpty());
        QVERIFY2(err.contains("no Thunderstore page"), qPrintable(err));
        game.thunderstoreSlug = "palworld";
        leftOut.clear();
        const QByteArray code = PackSync::encodeR2ModmanPayload(game, profile, &leftOut, &err);
        QVERIFY2(code.startsWith("#r2modman\n"), qPrintable(err));
        QCOMPARE(leftOut, (QStringList{"12", "LocalMod"}));

        // r2modman looks up "export.r2x" by its exact name in a real zip, and keeps configs in config/.
        const QString file = dir.filePath("code.r2z");
        QVERIFY(write(file, QByteArray::fromBase64(code.mid(10))));
        QProcess list;
        list.start("bsdtar", {"-tf", file});
        QVERIFY(list.waitForFinished());
        QVERIFY(contents(file).startsWith("PK\x03\x04"));
        const QList<QByteArray> names = list.readAllStandardOutput().split('\n');
        QVERIFY(names.contains("export.r2x") && names.contains("config/a.cfg"));
        list.start("bsdtar", {"-xOf", file, "export.r2x"});
        QVERIFY(list.waitForFinished());
        const QVariantMap yaml = parseYaml(QString::fromUtf8(list.readAllStandardOutput())).toMap();
        // Listed under a version r2modman can find...
        const QVariantMap shim = yaml.value("mods").toList()[0].toMap();
        QCOMPARE(shim.value("name").toString(), QString("Thunderstore-unreal_shimloader"));
        QCOMPARE(shim.value("version").toMap().value("major").toString(), QString("1"));

        // ...and swapped for UE4SS itself on the way back in.
        QVERIFY(write(dir.filePath("code"), code));
        PackContents pack;
        QVERIFY2(PackSync::readPack(game, dir.filePath("code"), dir.filePath("data"), &pack, &err), qPrintable(err));
        QCOMPARE(pack.profileName, profile.name);
        QCOMPARE(pack.community, QString("palworld"));
        QCOMPARE(pack.mods.size(), 2);
        QVERIFY(pack.mods[0].pkg.downloadUrl.contains("RE-UE4SS"));
        QCOMPARE(pack.mods[0].mod.id, QString("Thunderstore-unreal_shimloader"));
        QVERIFY(!pack.mods[1].mod.enabled);
        QCOMPARE(pack.settings.keys(), QStringList{"BepInEx/config/a.cfg"});

        profile.mods = {profile.mods[3]};
        QVERIFY(PackSync::encodeR2ModmanPayload(game, profile, &leftOut, &err).isEmpty());
        QVERIFY2(err.contains("this pack has none"), qPrintable(err));
    }

    void hostilePacksAreStopped() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "g";
        game.installPath = dir.filePath("game");
        game.thunderstoreSlug = "g";
        QVERIFY(QDir().mkpath(game.installPath));
        PackContents pack;
        QString err;
        const auto rejected = [&](const QString &path) {
            err.clear();
            return !PackSync::readPack(game, path, dir.filePath("data"), &pack, &err) && !err.isEmpty();
        };
        const QByteArray list = "profileName: x\nmods: []\n";

        // 400 MB of zeros in a 400 kB zip.
        QVERIFY(write(dir.filePath("bomb/export.r2x"), list));
        QVERIFY(QDir().mkpath(dir.filePath("bomb/config")));
        QFile big(dir.filePath("bomb/config/big.txt"));
        QVERIFY(big.open(QIODevice::WriteOnly) && big.resize(400LL * 1024 * 1024));
        big.close();
        QVERIFY(zip(dir.filePath("bomb"), dir.filePath("bomb.r2z")));
        QVERIFY(QFileInfo(dir.filePath("bomb.r2z")).size() < 1024 * 1024);
        QVERIFY(rejected(dir.filePath("bomb.r2z")));
        QVERIFY2(err.contains("far more"), qPrintable(err));
        pack = {};
        QVERIFY(QDir(dir.filePath("data")).isEmpty());

        // Only zips: a tar can carry hard links and devices.
        QCOMPARE(QProcess::execute("bsdtar", {"-cf", dir.filePath("tar.r2z"), "-C", dir.filePath("bomb"), "export.r2x"}), 0);
        QVERIFY(rejected(dir.filePath("tar.r2z")));

        // Links inside the zip are dropped, wherever they point.
        QVERIFY(write(dir.filePath("secret.txt"), "secret"));
        QVERIFY(write(dir.filePath("link/export.r2x"), list));
        QVERIFY(QDir().mkpath(dir.filePath("link/config")));
        QVERIFY(QFile::link(dir.filePath("secret.txt"), dir.filePath("link/config/a.txt")));
        QVERIFY(QFile::link("../export.r2x", dir.filePath("link/config/b.txt")));
        QVERIFY(QFile::link(dir.path(), dir.filePath("link/mods")));
        QFile::setPermissions(dir.filePath("link/config"), QFile::ReadOwner | QFile::ExeOwner); // Nothing can be deleted from it
        QVERIFY(zip(dir.filePath("link"), dir.filePath("link.r2z")));
        QFile::setPermissions(dir.filePath("link/config"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY2(PackSync::readPack(game, dir.filePath("link.r2z"), dir.filePath("data"), &pack, &err), qPrintable(err));
        QCOMPARE(pack.settings.size(), 0);
        pack = {};
        QVERIFY(QDir(dir.filePath("data")).isEmpty());

        QByteArray many = "profileName: x\nmods:\n";
        for (int i = 0; i < 1001; ++i)
            many += "- {name: A-M" + QByteArray::number(i) + ", version: {major: 1, minor: 0, patch: 0}, enabled: true}\n";
        QVERIFY(write(dir.filePath("many/export.r2x"), many));
        QVERIFY(zip(dir.filePath("many"), dir.filePath("many.r2z")));
        QVERIFY(rejected(dir.filePath("many.r2z")));
        QVERIFY2(err.contains("too many"), qPrintable(err));

        QVERIFY(rejected(dir.filePath("nothing-here")));
        QVERIFY(write(dir.filePath("junk.modbox.zip"), "PK not really a zip"));
        QVERIFY(rejected(dir.filePath("junk.modbox.zip")));
    }

    void wifiShareOnlyAnswersItsOwnLink() {
        QTemporaryDir dir;
        const QByteArray payload = QByteArray(3 * 1024 * 1024, 'x') + "end";
        QVERIFY(write(dir.filePath("my pack.modbox.zip"), payload));
        PackSync sync;
        QString link, err;
        QVERIFY2(sync.startLanShare(dir.filePath("my pack.modbox.zip"), &link, &err), qPrintable(err));
        const QByteArray path = QUrl(link).path(QUrl::FullyEncoded).toLatin1();
        QVERIFY2(path.count('/') == 2 && path.size() > 27 && path.endsWith("/my%20pack.modbox.zip"), path);
        int served = 0;
        connect(&sync, &PackSync::lanPeerDownloaded, this, [&] { ++served; });
        const auto ask = [&](const QList<QByteArray> &pieces) {
            QTcpSocket socket;
            QByteArray answer;
            connect(&socket, &QTcpSocket::readyRead, this, [&] { answer += socket.readAll(); });
            socket.connectToHost(QHostAddress::LocalHost, sync.lanSharePort());
            for (const QByteArray &piece : pieces) {
                QTest::qWait(30); // Requests may arrive in pieces
                socket.write(piece);
            }
            if (!QTest::qWaitFor([&] { return socket.state() == QAbstractSocket::UnconnectedState; }, 5000))
                return QByteArray("hangs");
            return answer + socket.readAll();
        };
        QVERIFY(ask({"GET / HTTP/1.1\r\n\r\n"}).startsWith("HTTP/1.1 404"));
        QVERIFY(ask({"GET /my%20pack.modbox.zip HTTP/1.1\r\n\r\n"}).startsWith("HTTP/1.1 404"));
        QVERIFY(ask({"GET /../../etc/passwd HTTP/1.1\r\n\r\n"}).startsWith("HTTP/1.1 404"));
        QVERIFY(ask({"POST " + path + " HTTP/1.1\r\n\r\n"}).startsWith("HTTP/1.1 405"));
        QVERIFY(ask({QByteArray(9000, 'a')}).startsWith("HTTP/1.1 405"));
        QCOMPARE(served, 0);
        const QByteArray answer = ask({"GET " + path.left(5), path.mid(5) + " HTTP/1.1\r\nHost: x\r\n", "\r\n"});
        QVERIFY(answer.startsWith("HTTP/1.1 200"));
        QCOMPARE(answer.mid(answer.indexOf("\r\n\r\n") + 4), payload);
        QCOMPARE(served, 1);

        // A crowd that never asks for anything gets a few places, and stopping sends everyone away.
        std::vector<std::unique_ptr<QTcpSocket>> idle;
        for (int i = 0; i < 12; ++i) {
            idle.push_back(std::make_unique<QTcpSocket>());
            idle.back()->connectToHost(QHostAddress::LocalHost, sync.lanSharePort());
        }
        const auto connected = [&] {
            return int(std::count_if(idle.begin(), idle.end(), [](const auto &s) { return s->state() == QAbstractSocket::ConnectedState; }));
        };
        QTest::qWait(200);
        QTRY_COMPARE(connected(), 4);
        sync.stopLanShare();
        QTRY_COMPARE(connected(), 0);
        QVERIFY(sync.lanShareUrl().isEmpty());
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

    void getModsShowsMoreOnRequest() {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", 1));
        const auto restoreProxy = qScopeGuard([] { QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy); });
        QTemporaryDir dir;
        QJsonArray catalog;
        for (int i = 0; i < 200; ++i) {
            catalog.append(QJsonObject{{"name", QString("Mod%1").arg(i)}, {"full_name", QString("Me-Mod%1").arg(i)}, {"owner", "Me"},
                                       {"versions", QJsonArray{QJsonObject{{"version_number", "1.0.0"}, {"dependencies", QJsonArray{}},
                                                                           {"download_url", "http://127.0.0.1:1/x"}, {"downloads", 1000 - i}}}}});
        }
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"), QJsonDocument(catalog).toJson()));
        QVERIFY(QDir().mkpath(dir.filePath("games/Alpha")));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("games/Alpha"), "BepInEx", "alpha", "", ""));
        backend.selectGameById("custom-alpha");
        backend.refreshStore(false);
        QCOMPARE(backend.storePackages().size(), 80);
        QCOMPARE(backend.storeMore(), 120);
        backend.showMoreStore();
        QCOMPARE(backend.storePackages().size(), 160);
        QCOMPARE(backend.storePackages().value(100).toMap().value("name").toString(), QString("Mod100"));
        backend.showMoreStore();
        QCOMPARE(backend.storePackages().size(), 200);
        QCOMPARE(backend.storeMore(), 0);
        // A new search starts at the top again.
        backend.setStoreQuery("Mod1");
        QCOMPARE(backend.storePackages().size(), 80);
        QCOMPARE(backend.storeMore(), 111 - 80);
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

    void shortcutsStayTogetherWhateverTheirIdContains() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        QByteArray vdf = QByteArray("\0shortcuts\0", 11);
        const QStringList titles = {"Alpha", "Beta", "Gamma"};
        for (int i = 0; i < titles.size(); ++i) {
            const QString folder = dir.filePath("games/" + titles[i]);
            QVERIFY(write(folder + "/Game.exe", "MZ"));
            // 0x01 and 0x08 also mark a text field and the end of a list.
            vdf += QByteArray("\0", 1) + QByteArray::number(i) + QByteArray("\0\2appid\0", 8) + QByteArray("\x01\x08\x01\x81", 4);
            vdf += QByteArray("\1AppName\0", 9) + titles[i].toUtf8() + '\0';
            vdf += QByteArray("\1Exe\0", 5) + (folder + "/Game.exe").toUtf8() + '\0';
            vdf += QByteArray("\1StartDir\0", 10) + folder.toUtf8() + '\0' + '\x08';
        }
        QVERIFY(write(steam + "/userdata/1/config/shortcuts.vdf", vdf + "\x08\x08"));
        const QList<GameEntry> games = GameDiscovery::scanSteam(steam);
        QCOMPARE(games.size(), 3);
        for (const GameEntry &g : games)
            QCOMPARE(g.installPath, dir.filePath("games/" + g.title));
    }

    void packSettingsComeBackWithoutLosingTheUsersOwn() {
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

        // The pack's settings win while it is on, and the user's own come back afterwards.
        QVERIFY(write(gameDir + "/BepInEx/config/custom.cfg", "[Main]\nScale = 1.0\n"));
        PackContents pack;
        PackInstall install;
        QVERIFY2(PackSync::readPack(game, bundlePath, dir.filePath("data"), &pack, &err), qPrintable(err));
        QVERIFY2(PackSync::installPack(game, "Restored", pack, deployer, &install, &err), qPrintable(err));
        QCOMPARE(PackSync::finishPack(game, install.profileName, pack, deployer), 1);
        QVERIFY(deployer.deployProfile(game, install.profileName, false).ok);
        QVERIFY(read(gameDir + "/BepInEx/config/custom.cfg").contains("Scale = 2.5"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QVERIFY(read(gameDir + "/BepInEx/config/custom.cfg").contains("Scale = 1.0"));
    }

    void unrealSetupNeedsTheLoaderFiles() {
        QTemporaryDir dir;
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
        backend.rescanGames();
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

    void settingsKnowTheirChoicesAndRanges() {
        QTemporaryDir dir;
        const QString cfg = dir.filePath("com.chef.cfg");
        QVERIFY(write(cfg,
                      "[Kitchen]\n"
                      "## Which key opens the menu\n"
                      "# Setting type: KeyCode\n"
                      "# Default value: F1\n"
                      "# Acceptable values: None, F1, F2, Tab\n"
                      "MenuKey = F2\n"
                      "\n"
                      "## How fast food cooks\n"
                      "# Setting type: Single\n"
                      "# Default value: 1\n"
                      "# Acceptable value range: From 0.5 to 4\n"
                      "Speed = 1.5\n"
                      "\n"
                      "# Setting type: Int32\n"
                      "# Default value: 4\n"
                      "# Acceptable value range: From 1 to 8\n"
                      "Seats = 4\n"
                      "\n"
                      "# Setting type: LogLevel\n"
                      "# Default value: Error, Warning\n"
                      "# Acceptable values: None, Error, Warning, Info, All\n"
                      "# Multiple values can be set at the same time by separating them with , (e.g. Debug, Warning)\n"
                      "Logs = Error, Warning\n"
                      "\n"
                      "# Acceptable value range: From 9 to 1\n"
                      "Odd = 3\n"));
        const QList<ConfigField> fields = ConfigEditor::parseConfigFile(cfg);
        QCOMPARE(fields.size(), 5);
        QCOMPARE(fields[0].choices, QStringList({"None", "F1", "F2", "Tab"}));
        QVERIFY(!fields[0].multiple);
        QCOMPARE(fields[0].description, QString("Which key opens the menu"));
        QCOMPARE(fields[0].defaultValue, QString("F1"));
        QCOMPARE(fields[1].minimum, QString("0.5"));
        QCOMPARE(fields[1].maximum, QString("4"));
        QVERIFY(!fields[1].whole);
        QVERIFY(fields[2].whole);
        QVERIFY(fields[3].multiple);
        QCOMPARE(fields[3].description, QString());
        QVERIFY(fields[4].minimum.isEmpty()); // A range backwards is no range

        QVERIFY(fields[0].refusal("Tab").isEmpty());
        QVERIFY(fields[0].refusal("tab").isEmpty());
        QVERIFY(!fields[0].refusal("Escape").isEmpty());
        QVERIFY(fields[1].refusal("4").isEmpty());
        QVERIFY(!fields[1].refusal("4.5").isEmpty());
        QVERIFY(!fields[1].refusal("fast").isEmpty());
        QVERIFY(!fields[1].refusal("nan").isEmpty());
        QVERIFY(!fields[2].refusal("2.5").isEmpty());
        QVERIFY(fields[3].refusal("Error, Info").isEmpty());
        QVERIFY(!fields[3].refusal("Error, Loud").isEmpty());

        // The window turns a value away before it reaches the file.
        const QString chef = dir.filePath("Chef");
        QVERIFY(write(chef + "/Chef.exe", "MZ"));
        QVERIFY(QDir().mkpath(chef + "/BepInEx/config"));
        const QString placed = chef + "/BepInEx/config/com.chef.cfg";
        QVERIFY(QFile::copy(cfg, placed));
        const QByteArray before = read(placed);
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Chef", chef, "BepInEx", "", "", ""));
        const int at = backend.configFiles().indexOf("com.chef.cfg");
        QVERIFY2(at >= 0, qPrintable(backend.configFiles().join(", ")));
        backend.setSelectedConfigIndex(at);
        backend.updateConfigValue("Kitchen", "Speed", "9");
        QCOMPARE(read(placed), before);
        QVERIFY(backend.statusError());
        backend.updateConfigValue("Kitchen", "Speed", "2.25");
        QVERIFY(read(placed).contains("Speed = 2.25\n"));
    }

    void hugeSettingsFilesStayUsable() {
        QTemporaryDir dir;
        const QString configs = dir.filePath("game/BepInEx/config");
        QVERIFY(QDir().mkpath(configs));
        QByteArray huge = "[Items]\n";
        for (int i = 0; i < 100000; ++i)
            huge += "Item" + QByteArray::number(i) + " = " + QByteArray::number(i) + "\n";
        QVERIFY(write(configs + "/com.mod.huge.cfg", huge));
        QVERIFY(write(configs + "/BepInEx.cfg", "[Logging.Console]\nEnabled = false\n"));
        QVERIFY(write(configs + "/zz.mod.cfg", "[A]\nB = 1\n"));

        const QList<ConfigField> fields = ConfigEditor::parseConfigFile(configs + "/com.mod.huge.cfg");
        QCOMPARE(fields.size(), ConfigEditor::maxFields);
        // Saving one of them keeps the settings that aren't shown.
        QString err;
        QVERIFY2(ConfigEditor::updateConfigValue(configs + "/com.mod.huge.cfg", "Items", "Item3", "7", &err), qPrintable(err));
        QCOMPARE(contents(configs + "/com.mod.huge.cfg"), QByteArray(huge).replace("Item3 = 3\n", "Item3 = 7\n"));

        // The loader's own file comes after those of the mods.
        GameEntry game;
        game.id = "demo";
        game.installPath = dir.filePath("game");
        game.loaderType = "BepInEx";
        QStringList files;
        for (const QString &path : ConfigEditor::discoverConfigFiles(game, ProfileEntry{}))
            files << QFileInfo(path).fileName();
        QCOMPARE(files, QStringList({"com.mod.huge.cfg", "zz.mod.cfg", "BepInEx.cfg"}));
    }

    void packSyncRoundTripsABundleOverTheNetwork() {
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

        QString err;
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
        QCOMPARE(fetched, contents(zipPath));
        sync.stopLanShare();

        const QString pulledPath = dir.filePath("pulled.modbox.zip");
        QVERIFY(write(pulledPath, fetched));
        PackContents pack;
        PackInstall install;
        QVERIFY2(PackSync::readPack(game, pulledPath, deployer.dataRoot(), &pack, &err), qPrintable(err));
        QVERIFY2(PackSync::installPack(game, "FriendPack", pack, deployer, &install, &err), qPrintable(err));
        QCOMPARE(install.installed, 1);
        const GameModState after = deployer.loadState(game.id);
        const ProfileEntry *friendProf = after.findProfile("FriendPack");
        QVERIFY(friendProf);
        QCOMPARE(friendProf->mods.size(), 1);
        QCOMPARE(friendProf->mods[0].name, QString("HDHud"));
    }

    // A click on Play Original while a mod is still on its way.
    void downloadsNeverUndoPlayOriginal() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        QVERIFY(store.add("Me-Late-1.0.0", {{"plugins/late.dll", "x"}}));
        const QString game = dir.filePath("games/Alpha");
        QVERIFY(QDir().mkpath(game + "/BepInEx"));
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"Late\",\"full_name\":\"Me-Late\",\"owner\":\"Me\",\"versions\":[{\"version_number\":\"1.0.0\","
                      "\"dependencies\":[],\"download_url\":\"" + store.url().toUtf8() + "/package/download/Me/Late/1.0.0/\"}]}]"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "BepInEx", "alpha", "", "true"));
        backend.refreshStore(false);
        backend.installStorePackage("Me-Late");
        QVERIFY(backend.busy());
        backend.launchOriginalGame();
        QTRY_VERIFY(!backend.busy());

        QCOMPARE(backend.activeProfile(), QString("Vanilla"));
        QVERIFY(!QFileInfo::exists(game + "/BepInEx/plugins/late.dll"));
        const GameModState state = Deployer(dir.filePath("data")).loadState("custom-alpha");
        QCOMPARE(state.findProfile("Default")->mods.size(), 1);
        QVERIFY2(backend.statusMessage().startsWith("Added Late to Modded."), qPrintable(backend.statusMessage()));
        QVERIFY2(!backend.statusMessage().contains("ready to play"), qPrintable(backend.statusMessage()));
    }

    void aMissingDependencyIsNotForgotten() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        QVERIFY(store.add("Me-Main-1.0.0", {{"plugins/main.dll", "x"}}));
        const auto entry = [&](const QByteArray &name, const QByteArray &needs) {
            return "{\"name\":\"" + name + "\",\"full_name\":\"Me-" + name + "\",\"owner\":\"Me\",\"versions\":[{\"version_number\":\"1.0.0\","
                   "\"dependencies\":[" + needs + "],\"download_url\":\"" + store.url().toUtf8() + "/package/download/Me/" + name + "/1.0.0/\"}]}";
        };
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"), "[" + entry("Main", "\"Me-Gone-1.0.0\"") + "," + entry("Gone", "") + "]"));
        QVERIFY(QDir().mkpath(dir.filePath("Alpha/BepInEx")));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "alpha", "", ""));
        backend.refreshStore(false);
        backend.installStorePackage("Me-Main");
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().contains("Gone"), qPrintable(backend.statusMessage()));
        QCOMPARE(backend.mods().size(), 1);
        QVERIFY(!backend.storePackages()[0].toMap().value("updateAvailable").toBool());
    }

    void nexusLinksAskFirstAndFindTheirGame() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("mod/plugins/sky.dll"), "x"));
        QVERIFY(zip(dir.filePath("mod"), dir.filePath("mod.zip")));
        const QByteArray archive = contents(dir.filePath("mod.zip"));
        QTcpServer nexus;
        QVERIFY(nexus.listen(QHostAddress::LocalHost));
        const QByteArray url = "http://127.0.0.1:" + QByteArray::number(nexus.serverPort());
        QStringList asked;
        connect(&nexus, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = nexus.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&, socket] {
                const QByteArray path = socket->readAll().split(' ').value(1);
                asked << QString::fromLatin1(path);
                const QByteArray body = path.contains("download_link") ? "[{\"URI\":\"" + url + "/file/Sky%20Mod-12-1-0-99.zip?md5=a\"}]"
                                        : path.startsWith("/file/")    ? archive
                                                                       : QByteArray("{\"name\":\"Sky <b>Mod</b>\"}");
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        for (const QString name : {"Alpha", "Beta"})
            QVERIFY(QDir().mkpath(dir.filePath(name + "/BepInEx")));
        Backend backend(paths, dir.filePath("data"), true);
        backend.setNexusUrl(url);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "", "alpha", ""));
        QVERIFY(backend.addCustomGame("Beta", dir.filePath("Beta"), "BepInEx", "", "beta", ""));
        backend.selectGameById("custom-beta");
        const QString link = "nxm://alpha/mods/12/files/34?key=k&expires=9";

        // A game that isn't there: nothing is asked or installed, whatever is selected.
        backend.setNexusApiKey(" secret ");
        backend.handleNxmLink("nxm://skyrimspecialedition/mods/1/files/2?key=a&expires=1");
        QVERIFY(backend.statusError());
        QVERIFY(backend.statusMessage().contains("skyrimspecialedition"));
        QVERIFY(asked.isEmpty());

        // No key yet: the link waits for it.
        backend.setNexusApiKey("");
        backend.handleNxmLink(link);
        QVERIFY(asked.isEmpty());
        backend.setNexusApiKey("secret");
        QTRY_VERIFY(!backend.pendingLink().isEmpty());
        QCOMPARE(backend.pendingLink().value("gameTitle").toString(), QString("Alpha"));
        QCOMPARE(backend.pendingLink().value("modName").toString(), QString("Sky <b>Mod</b>"));

        // No means no.
        backend.dismissLink();
        backend.acceptLink();
        QVERIFY(!backend.busy());
        QCOMPARE(asked.size(), 1);

        // A search that hides the game doesn't send the mod elsewhere.
        backend.setGameFilter("Beta");
        backend.handleNxmLink(link);
        QTRY_VERIFY(!backend.pendingLink().isEmpty());
        backend.acceptLink();
        QTRY_VERIFY(!backend.busy());
        QVERIFY(asked.contains("/v1/games/alpha/mods/12/files/34/download_link.json?key=k&expires=9"));
        QVERIFY(QFileInfo::exists(dir.filePath("Alpha/BepInEx/plugins/sky.dll")));
        QVERIFY(QDir(dir.filePath("Beta/BepInEx")).isEmpty());
        QVERIFY(QDir(dir.filePath("data/downloads")).isEmpty());
    }

    void failedImportsKeepWhatTheUserAdded() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path()); // Has nothing, so every download fails
        QVERIFY(write(dir.filePath("r2/export.r2x"), "profileName: Friday\nmods:\n  - name: Me-Gone\n    version:\n      major: 1\n      minor: 0\n"
                                                     "      patch: 0\n    enabled: true\n"));
        QVERIFY(zip(dir.filePath("r2"), dir.filePath("friday.r2z")));
        QVERIFY(write(dir.filePath("mine/plugins/mine.dll"), "mine"));
        const QString game = dir.filePath("Alpha");
        QVERIFY(QDir().mkpath(game + "/BepInEx"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.setThunderstoreUrl(store.url());
        QVERIFY(backend.addCustomGame("Alpha", game, "BepInEx", "alpha", "", ""));
        backend.importUniversalPack(dir.filePath("friday.r2z"));
        QVERIFY(backend.busy());
        QCOMPARE(backend.activeProfile(), QString("Friday"));
        QVERIFY(backend.installLocalMod(dir.filePath("mine")));
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.statusError());
        QCOMPARE(backend.activeProfile(), QString("Friday"));
        QCOMPARE(backend.mods().size(), 1);
        QVERIFY(QFileInfo::exists(game + "/BepInEx/plugins/mine.dll"));

        // With nothing in it, the pack goes again.
        backend.selectProfile("Default");
        backend.importUniversalPack(dir.filePath("friday.r2z"));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.activeProfile(), QString("Default"));
        QCOMPARE(backend.profiles().size(), 3);
    }

    void changesFromOutsideShowUp() {
        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.filePath("Alpha")));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "", "alpha", ""));
        QCOMPARE(backend.activeProfile(), QString("Default"));
        QVERIFY(Deployer(dir.filePath("data")).setActiveProfile("custom-alpha", "Vanilla")); // the bar plugin
        QTRY_COMPARE(backend.activeProfile(), QString("Vanilla"));
    }

    // Steam makes a game's Proton folder on its first start, while Modbox may be open.
    void theFirstStartFinishesTheSetup() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        const QString game = steam + "/steamapps/common/Solo";
        QVERIFY(write(steam + "/steamapps/libraryfolders.vdf", "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + steam.toUtf8() + "\"\n\t}\n}\n"));
        QVERIFY(write(steam + "/steamapps/appmanifest_4242.acf", "\"AppState\"\n{\n\t\"appid\"\t\t\"4242\"\n\t\"name\"\t\t\"Solo\"\n\t\"installdir\"\t\t\"Solo\"\n}\n"));
        QVERIFY(write(game + "/Solo.exe", peHeader(0x8664)));
        QVERIFY(QDir().mkpath(game + "/Solo_Data"));
        QVERIFY(write(dir.filePath("loader/winhttp.dll"), "x"));
        QVERIFY(write(dir.filePath("loader/doorstop_config.ini"), "enabled=true"));
        QVERIFY(write(dir.filePath("loader/BepInEx/core/BepInEx.dll"), "x"));

        DiscoveryPaths paths;
        paths.steamRoot = steam;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.selectGameById("steam-4242");
        backend.updateGameSettings("", "solo", "BepInEx", "true");
        QCOMPARE(backend.setupStep(), QString("setup"));
        QVERIFY(backend.installLocalMod(dir.filePath("loader")));
        QCOMPARE(backend.setupStep(), QString("firstStart"));
        QVERIFY2(!backend.statusMessage().contains("ready to play"), qPrintable(backend.statusMessage()));

        const QString reg = steam + "/steamapps/compatdata/4242/pfx/user.reg";
        QVERIFY(write(reg, "WINE REGISTRY Version 2\n"));
        backend.launchWithMods();
        QVERIFY(read(reg).contains("\"winhttp\"=\"native,builtin\""));
        QCOMPARE(backend.setupStep(), QString("ready"));
    }

    void oneFolderIsOneGame() {
        QTemporaryDir dir;
        for (const char *folder : {"Alpha", "Other", "mod/BepInEx/plugins"})
            QVERIFY(QDir().mkpath(dir.filePath(folder)));
        QVERIFY(write(dir.filePath("mod/BepInEx/plugins/a.dll"), "x"));
        QVERIFY(QFile::link(dir.filePath("Alpha"), dir.filePath("shortcut")));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("", dir.filePath("Alpha"), "BepInEx", "", "", "")); // Named after its folder
        QCOMPARE(backend.selectedGameId(), QString("custom-alpha"));
        QVERIFY(backend.installLocalMod(dir.filePath("mod")));

        QVERIFY(!backend.addCustomGame("Again", dir.filePath("shortcut"), "BepInEx", "", "", ""));
        QVERIFY2(backend.statusMessage().contains("Alpha"), qPrintable(backend.statusMessage()));
        QVERIFY(!backend.addCustomGame("Alpha", dir.filePath("Other"), "BepInEx", "", "", ""));
        QCOMPARE(backend.games().size(), 1);
        QVERIFY(backend.addCustomGame("Alpha", "file://" + dir.filePath("Alpha"), "BepInEx", "alpha", "", "")); // New details
        QCOMPARE(backend.currentGame().value("thunderstoreSlug").toString(), QString("alpha"));

        QVERIFY(backend.removeCustomGame("custom-alpha"));
        QVERIFY(!QFileInfo::exists(dir.filePath("Alpha/BepInEx/plugins/a.dll")));
        QCOMPARE(backend.games().size(), 0);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "", "", ""));
        QCOMPARE(backend.mods().size(), 1); // Its packs were kept
    }

    // A mod can bring a program in a folder of its own, which looks like the real game one level down.
    void modsNeverMoveTheGame() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Alpha");
        QVERIFY(write(game + "/readme.txt", "x"));
        QVERIFY(write(dir.filePath("mod/Tool/Tool.exe"), peHeader(0x8664)));
        QVERIFY(write(dir.filePath("mod/Tool/Tool_Data/x"), "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", ""));
        QVERIFY(backend.installLocalMod(dir.filePath("mod")));
        QVERIFY(QFileInfo::exists(game + "/Tool/Tool.exe"));
        backend.rescanGames();
        QCOMPARE(backend.currentGame().value("installPath").toString(), game);
        backend.selectProfile("Vanilla");
        QVERIFY(!QFileInfo::exists(game + "/Tool"));
    }

    void renamedAndDeletedPacksKeepTheGameRight() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Alpha");
        QVERIFY(QDir().mkpath(game + "/BepInEx"));
        QVERIFY(write(dir.filePath("mod/plugins/a.dll"), "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "BepInEx", "", "", ""));
        QVERIFY(backend.createProfile("Friday", false));
        QVERIFY(backend.installLocalMod(dir.filePath("mod")));
        QVERIFY(!backend.renameProfile("Friday", "Original"));
        QVERIFY(backend.statusError());
        QVERIFY(backend.renameProfile("Friday", " Saturday "));
        QCOMPARE(backend.activeProfile(), QString("Saturday"));
        QCOMPARE(backend.currentGame().value("deployedProfile").toString(), QString("Saturday"));
        QCOMPARE(backend.mods().size(), 1);
        QVERIFY(QFileInfo::exists(game + "/BepInEx/plugins/a.dll"));

        backend.deleteProfile("Saturday");
        QCOMPARE(backend.activeProfile(), QString("Default"));
        QVERIFY(!QFileInfo(game + "/BepInEx/plugins/a.dll").isSymLink());
        QVERIFY(!QFileInfo::exists(game + "/BepInEx/plugins/a.dll"));
    }

    // A game that saves over a mod's file must not lose either one, and the player has to hear of it.
    void keptOriginalsAreMentioned() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Alpha");
        QVERIFY(write(game + "/Saves/slot.sav", "mine"));
        QVERIFY(write(dir.filePath("mod/Saves/slot.sav"), "mod"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", "true"));
        QVERIFY(backend.installLocalMod(dir.filePath("mod")));
        QVERIFY(QFile::remove(game + "/Saves/slot.sav"));
        QVERIFY(write(game + "/Saves/slot.sav", "later"));
        backend.launchOriginalGame();
        QCOMPARE(read(game + "/Saves/slot.sav"), QByteArray("later"));
        QVERIFY2(backend.statusMessage().contains("Saves/slot.sav changed while mods were on"), qPrintable(backend.statusMessage()));
        backend.rescanGames();
        backend.deployActiveProfile();
        QVERIFY2(!backend.statusMessage().contains("slot.sav"), qPrintable(backend.statusMessage()));
    }

    void heroicGamesKnowTheirPrefix() {
        QTemporaryDir dir;
        const QString heroic = dir.filePath("heroic");
        QVERIFY(QDir().mkpath(dir.filePath("Solo")));
        QVERIFY(write(heroic + "/legendaryConfig/legendary/installed.json",
                      "{\"Abc\":{\"title\":\"Solo\",\"executable\":\"Solo.exe\",\"install_path\":\"" + dir.filePath("Solo").toUtf8() + "\"}}"));
        const auto prefix = [&](const QByteArray &type) {
            write(heroic + "/GamesConfig/Abc.json", "{\"Abc\":{\"winePrefix\":\"" + dir.filePath("prefix").toUtf8()
                                                        + "\",\"wineVersion\":{\"type\":\"" + type + "\"}},\"version\":\"v0\"}");
            const QList<GameEntry> games = GameDiscovery::scanHeroic(heroic + "/legendaryConfig/legendary/installed.json");
            return games.size() == 1 ? games.first().protonPrefix : QString("no game");
        };
        QCOMPARE(prefix("proton"), dir.filePath("prefix/pfx")); // Also before the first start
        QCOMPARE(prefix("wine"), dir.filePath("prefix"));
    }

    void toolsNextToTheGameAreNotTheGame() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("bg3/bin/bg3.exe"), "x"));
        QVERIFY(write(dir.filePath("bg3/Launcher/LariLauncher.exe"), "x"));
        QCOMPARE(GameDiscovery::resolveGameRoot(dir.filePath("bg3")), dir.filePath("bg3"));
        QVERIFY(write(dir.filePath("witcher/bin/x64/witcher3.exe"), "x"));
        QVERIFY(write(dir.filePath("witcher/Merger/WitcherScriptMerger.exe"), "x"));
        QCOMPARE(GameDiscovery::resolveGameRoot(dir.filePath("witcher")), dir.filePath("witcher"));
        QVERIFY(write(dir.filePath("plate/PlateUp/PlateUp.exe"), "x")); // One folder deeper is still found
        QCOMPARE(GameDiscovery::resolveGameRoot(dir.filePath("plate")), dir.filePath("plate/PlateUp"));
    }

    void flatpakLaunchersNeedToSeeTheMods() {
        QTemporaryDir dir;
        const QString home = dir.path(), app = "com.valvesoftware.Steam", mods = home + "/.local/share/modbox";
        QCOMPARE(GameDiscovery::flatpakOf(home + "/.var/app/" + app + "/.local/share/Steam"), app);
        QCOMPARE(GameDiscovery::flatpakOf(home + "/.local/share/Steam"), QString());
        QVERIFY(GameDiscovery::flatpakMaySee("", mods, home));
        QVERIFY(GameDiscovery::flatpakMaySee("net.lutris.Lutris", mods, home));
        QVERIFY(!GameDiscovery::flatpakMaySee(app, mods, home));
        const auto allow = [&](const QByteArray &places) {
            write(home + "/.local/share/flatpak/overrides/" + app, "[Context]\nfilesystems=" + places + ";\n");
            return GameDiscovery::flatpakMaySee(app, mods, home);
        };
        QVERIFY(allow("/mnt/games;~/.local/share/modbox"));
        QVERIFY(allow("xdg-data/modbox:create"));
        QVERIFY(allow("home"));
        QVERIFY(!allow("~/.local/share/modbox:ro"));
        QVERIFY(!allow("!home"));
        QVERIFY(!allow("~/.local/share/mod"));

        // The window says so before anything is downloaded.
        const QString steam = dir.filePath(".var/app/" + app + "/Steam");
        QVERIFY(write(steam + "/steamapps/appmanifest_1.acf", "\"AppState\"\n{\n\"appid\" \"1\"\n\"name\" \"Alpha\"\n\"installdir\" \"Alpha\"\n\"StateFlags\" \"4\"\n}\n"));
        QVERIFY(write(steam + "/steamapps/common/Alpha/Alpha.exe", "x"));
        QVERIFY(QDir().mkpath(steam + "/steamapps/common/Alpha/BepInEx"));
        DiscoveryPaths paths;
        paths.steamRoot = steam;
        Backend backend(paths, dir.filePath("data"), true);
        QCOMPARE(backend.games().size(), 1);
        QCOMPARE(backend.setupStep(), QString("unsupported"));
        QVERIFY(backend.unsupportedReason().contains("Steam from Flatpak"));
        QCOMPARE(backend.unsupportedCommand(), "flatpak override --user --filesystem=" + dir.filePath("data") + " " + app);
    }

    void gamesWithTheirOwnSupportCanBeSetUp() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        struct Game { const char *id, *title, *file, *loader; };
        const QList<Game> games{{"413150", "Stardew Valley", "StardewValley", "SMAPI"}, {"1086940", "Baldur's Gate 3", "bin/bg3.exe", "BG3"},
                                {"1091500", "Cyberpunk 2077", "bin/x64/Cyberpunk2077.exe", "REDengine"}, {"489830", "Skyrim Special Edition", "SkyrimSE.exe", "CreationEngine"}};
        QVERIFY(write(steam + "/steamapps/libraryfolders.vdf", "\"libraryfolders\"\n{\n\"0\"\n{\n\"path\" \"" + steam.toUtf8() + "\"\n}\n}\n"));
        for (const Game &game : games) {
            QVERIFY(write(steam + "/steamapps/common/" + game.title + "/" + game.file, "x"));
            QVERIFY(write(steam + "/steamapps/appmanifest_" + game.id + ".acf", QByteArray("\"AppState\"\n{\n\"appid\" \"") + game.id + "\"\n\"name\" \"" + game.title
                                                                                + "\"\n\"installdir\" \"" + game.title + "\"\n\"StateFlags\" \"4\"\n}\n"));
        }
        DiscoveryPaths paths;
        paths.steamRoot = steam;
        Backend backend(paths, dir.filePath("data"), true);
        QCOMPARE(backend.games().size(), games.size());
        for (const Game &game : games) {
            backend.selectGameById(QStringLiteral("steam-") + game.id);
            QCOMPARE(backend.currentGame().value("title").toString(), QString(game.title));
            QCOMPARE(backend.currentGame().value("loaderType").toString(), QString(game.loader));
            QVERIFY2(backend.currentGame().value("modsAvailable").toBool(), game.title);
            QVERIFY2(backend.unsupportedReason().isEmpty() && backend.setupStep() != "unsupported", game.title);
        }
    }

    void unsupportedGamesSayWhatTheyNeed() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("Spire/SlayTheSpire.exe"), "x"));
        QVERIFY(write(dir.filePath("mod/thing.jar"), "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Slay the Spire", dir.filePath("Spire"), "", "", "slaythespire", ""));
        QCOMPARE(backend.setupStep(), QString("unsupported"));
        QVERIFY(backend.unsupportedReason().contains("ModTheSpire"));
        backend.runOneClickSetup();
        QVERIFY(backend.statusError() && !backend.busy());
        QVERIFY(backend.installLocalMod(dir.filePath("mod")));
        QVERIFY2(backend.statusMessage().contains("ModTheSpire") && !backend.statusMessage().contains("ready"), qPrintable(backend.statusMessage()));
    }

    void handAddedLoadersDecideTheKind() {
        ModEntry melon, bepinex;
        melon.id = "MelonLoader.x64";
        melon.files = QStringList{"version.dll", "MelonLoader/net6/MelonLoader.dll"};
        bepinex.id = "BepInEx_win_x64";
        bepinex.files = QStringList{"winhttp.dll", "BepInEx/core/BepInEx.dll"};
        ProfileEntry vanilla, pack;
        vanilla.name = "Vanilla";
        vanilla.isVanilla = true;
        pack.name = "Default";
        pack.mods = {melon};
        GameModState state;
        state.profiles = {vanilla, pack};
        state.activeProfile = "Vanilla"; // Its files are out of the game, so only the pack can tell
        QCOMPARE(Backend::loaderTypeIn(state, "BepInEx"), QString("MelonLoader"));
        QCOMPARE(Backend::loaderTypeIn(state, "UnrealPak"), QString("UnrealPak"));
        state.profiles[1].mods = {melon, bepinex};
        QCOMPARE(Backend::loaderTypeIn(state, "BepInEx"), QString("BepInEx"));
    }

    void theSavedCatalogIsSmallAndComplete() {
        StorePackage p = package("Me-Mod", {"A-B-1.0.0"}, 12345);
        p.description = "d";
        p.categories = {"Tools"};
        p.ratingScore = 3;
        p.deprecated = true;
        p.dateUpdated = "2026-01-01";
        const QList<StorePackage> back = StoreClient::parseThunderstoreCatalog(StoreClient::thunderstoreJson({p}));
        QCOMPARE(back.size(), 1);
        p.source = "thunderstore";
        QCOMPARE(back.first().toVariantMap(), p.toVariantMap());
        QCOMPARE(back.first().dependencies, p.dependencies);
    }

    void endlessDependencyChainsStop() {
        QList<StorePackage> catalog;
        for (int i = 0; i < 20000; ++i)
            catalog << package("A-M" + QString::number(i), {"A-M" + QString::number(i + 1) + "-1.0.0"});
        QVERIFY(StoreClient::resolveDependencies(catalog, "A-M0").size() < 500);
    }

    void extraFoldersAndWindowsPathsComeApart() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "custom-wrap";
        game.title = "Wrap";
        game.installPath = dir.filePath("Game");
        game.loaderType = "BepInEx";
        QVERIFY(QDir().mkpath(game.installPath));
        const Deployer deployer(dir.filePath("data"));
        const auto files = [&](const QString &name, const QMap<QString, QByteArray> &contents, bool packed = false) {
            for (auto it = contents.begin(); it != contents.end(); ++it)
                write(dir.filePath(name + "/" + it.key()), it.value());
            ModEntry hint, installed;
            hint.id = name;
            if (packed)
                zip(dir.filePath(name), dir.filePath(name + ".zip"));
            QString error;
            if (!deployer.installFromPath(game, "Default", dir.filePath(packed ? name + ".zip" : name), hint, &installed, &error))
                return QStringList{error};
            return installed.files;
        };
        QCOMPARE(files("wrapped", {{"CoolMod-1234-1-0/BepInEx/plugins/Cool.dll", "x"}, {"README.md", "x"}}, true), QStringList{"BepInEx/plugins/Cool.dll"});
        QCOMPARE(files("win", {{"BepInEx\\plugins\\WinMod.dll", "x"}}, true), QStringList{"BepInEx/plugins/WinMod.dll"});
        QCOMPARE(files("evil", {{"..\\..\\evil.dll", "x"}, {"ok.dll", "x"}}, true), QStringList{"BepInEx/plugins/evil/ok.dll"});
        QVERIFY(!QFileInfo::exists(dir.filePath("data/evil.dll")));
        QCOMPARE(files("same", {{"Cool/Cool/a.dll", "x"}, {"Cool/plugins/b.dll", "x"}}, true).size(), 2);

        QCOMPARE(files("menu", {{"ModMenu-1.2/BepInEx/plugins/Menu.dll", "x"}}, true), QStringList{"BepInEx/plugins/Menu.dll"});

        // A folder the game has itself says where the files go.
        game.loaderType = "Generic";
        QVERIFY(QDir().mkpath(game.installPath + "/Engine2"));
        QCOMPARE(files("own", {{"engine2/bin/a.dll", "x"}}), QStringList{"engine2/bin/a.dll"});
        QCOMPARE(files("other", {{"Some Mod/bin/b.dll", "x"}}), QStringList{"bin/b.dll"});
    }

    void updatesComeWithWhatTheyNeed() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        QVERIFY(store.add("Dev-CoreLib-2.0.0", {{"plugins/CoreLib.dll", "V2"}}));
        QVERIFY(store.add("Dev-New-1.0.0", {{"plugins/New.dll", "x"}}));
        const QByteArray url = store.url().toUtf8() + "/package/download/Dev/";
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"CoreLib\",\"full_name\":\"Dev-CoreLib\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"2.0.0\","
                      "\"dependencies\":[\"Dev-New-1.0.0\"],\"icon\":\"https://x/i.png\",\"download_url\":\"" + url + "CoreLib/2.0.0/\"}]},"
                      "{\"name\":\"New\",\"full_name\":\"Dev-New\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"1.0.0\",\"dependencies\":[],"
                      "\"download_url\":\"" + url + "New/1.0.0/\"}]}]"));
        const QString game = dir.filePath("Alpha");
        QVERIFY(QDir().mkpath(game + "/BepInEx"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "BepInEx", "alpha", "", ""));
        QVERIFY(write(dir.filePath("v1/plugins/CoreLib.dll"), "V1"));
        QVERIFY(write(dir.filePath("app/plugins/App.dll"), "x"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry core, app;
        core.id = "Dev-CoreLib";
        core.name = "CoreLib";
        core.version = "1.10.0";
        app.id = "Dev-App";
        app.name = "App";
        app.dependencies = {"Dev-CoreLib-1.0.0"};
        const GameEntry entry = GameDiscovery::loadCustomGames(dir.filePath("custom.json")).first();
        QVERIFY(deployer.installFromPath(entry, "Default", dir.filePath("v1"), core));
        QVERIFY(deployer.installFromPath(entry, "Default", dir.filePath("app"), app));
        QTRY_COMPARE(backend.outdatedModCount(), 1);
        QCOMPARE(backend.mods()[0].toMap().value("latestVersion").toString(), QString("2.0.0"));
        ModEntry clash;
        clash.id = "local-clash";
        clash.name = "Clash";
        QVERIFY(write(dir.filePath("clash/BepInEx/plugins/corelib.dll"), "x"));
        QVERIFY(deployer.installFromPath(entry, "Default", dir.filePath("clash"), clash));
        QTRY_COMPARE(backend.mods()[0].toMap().value("conflictSummary").toString(), QString("Clash"));
        QCOMPARE(backend.mods()[1].toMap().value("conflictSummary").toString(), QString());
        backend.removeMod("local-clash");
        backend.toggleMod("Dev-CoreLib");
        QVERIFY2(backend.statusMessage().contains("App"), qPrintable(backend.statusMessage()));
        backend.updateAllMods();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.outdatedModCount(), 0);
        QCOMPARE(backend.mods().size(), 3);
        QVERIFY(!backend.mods()[0].toMap().value("enabled").toBool()); // An update doesn't turn a mod on
        backend.toggleMod("Dev-CoreLib");
        QCOMPARE(read(game + "/BepInEx/plugins/CoreLib.dll"), QByteArray("V2"));

        QVERIFY(Backend::isNewerVersion("1.9.0", "1.10.0"));
        QVERIFY(!Backend::isNewerVersion("2.0", "2.0.0"));
        QVERIFY(!Backend::isNewerVersion("2.0.1", "2.0.0"));
        QVERIFY(!Backend::isNewerVersion("1.0.0", ""));
    }

    void updateAllSaysWhichUpdatesAreLeft() {
        QTemporaryDir dir;
        FakeThunderstore store(dir.path());
        QVERIFY(store.add("Dev-CoreLib-2.0.0", {{"plugins/CoreLib.dll", "V2"}}));
        const QByteArray url = store.url().toUtf8() + "/package/download/Dev/";
        QVERIFY(write(dir.filePath("data/cache/thunderstore-alpha.json"),
                      "[{\"name\":\"CoreLib\",\"full_name\":\"Dev-CoreLib\",\"owner\":\"Dev\",\"versions\":[{\"version_number\":\"2.0.0\","
                      "\"dependencies\":[],\"download_url\":\"" + url + "CoreLib/2.0.0/\"}]}]"));
        QTcpServer nexus;
        QVERIFY(nexus.listen(QHostAddress::LocalHost));
        connect(&nexus, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = nexus.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [socket] {
                socket->readAll();
                const QByteArray body = "{\"files\":[{\"file_id\":34,\"category_name\":\"OLD_VERSION\",\"version\":\"1\"},"
                                        "{\"file_id\":40,\"category_name\":\"MAIN\",\"version\":\"2\"}],"
                                        "\"file_updates\":[{\"old_file_id\":34,\"new_file_id\":40}]}";
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const QString game = dir.filePath("Alpha");
        QVERIFY(QDir().mkpath(game + "/BepInEx"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.setNexusUrl("http://127.0.0.1:" + QByteArray::number(nexus.serverPort()));
        backend.setNexusApiKey("secret");
        QVERIFY(backend.addCustomGame("Alpha", game, "BepInEx", "", "alpha", ""));
        QVERIFY(write(dir.filePath("core/plugins/CoreLib.dll"), "V1"));
        QVERIFY(write(dir.filePath("sky/plugins/Sky.dll"), "x"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry core, sky;
        core.id = "Dev-CoreLib";
        core.name = "CoreLib";
        core.version = "1.0.0";
        sky.id = "nexus-alpha-12-34";
        sky.name = "Sky";
        sky.source = "nexus";
        sky.sourceRef = "https://www.nexusmods.com/alpha/mods/12";
        sky.version = "1";
        const GameEntry entry = GameDiscovery::loadCustomGames(dir.filePath("custom.json")).first();
        QVERIFY(deployer.installFromPath(entry, "Default", dir.filePath("core"), core));
        QVERIFY(deployer.installFromPath(entry, "Default", dir.filePath("sky"), sky));
        QTRY_COMPARE(backend.mods().size(), 2);
        backend.checkModUpdates();
        QTRY_COMPARE(backend.outdatedModCount(), 1);
        backend.updateGameSettings("alpha", "alpha", "BepInEx", "");
        QTRY_COMPARE(backend.outdatedModCount(), 2);
        backend.updateAllMods();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.outdatedModCount(), 1);
        QVERIFY2(backend.statusMessage().contains("one at a time"), qPrintable(backend.statusMessage()));
    }

    void anUnreachableNexusIsSaidSo() {
        QTemporaryDir dir;
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const QByteArray url = "http://127.0.0.1:" + QByteArray::number(closed.serverPort());
        closed.close(); // Nobody answers there, as without a connection
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        QVERIFY(QDir().mkpath(dir.filePath("Alpha/BepInEx")));
        Backend backend(paths, dir.filePath("data"), true);
        backend.setNexusUrl(url);
        backend.setNexusApiKey("secret");
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "", "alpha", ""));
        const OpenedPages browser;
        backend.installNexusMod("https://www.nexusmods.com/alpha/mods/12", "nexus-alpha-12", "Sky");
        QTRY_VERIFY(!backend.busy());
        QVERIFY2(backend.statusMessage().startsWith("Couldn't download Sky: "), qPrintable(backend.statusMessage()));
        QVERIFY2(browser.urls.isEmpty(), qPrintable(browser.urls.join(' ')));
    }

    void nexusFilesTakeTheOldOnesPlace() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("mod/plugins/sky.dll"), "x"));
        QVERIFY(zip(dir.filePath("mod"), dir.filePath("mod.zip")));
        const QByteArray archive = contents(dir.filePath("mod.zip"));
        QTcpServer nexus;
        QVERIFY(nexus.listen(QHostAddress::LocalHost));
        const QByteArray url = "http://127.0.0.1:" + QByteArray::number(nexus.serverPort());
        QByteArray files;
        QStringList asked;
        connect(&nexus, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = nexus.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&, socket] {
                const QByteArray request = socket->readAll(), path = request.split(' ').value(1);
                asked << QString::fromLatin1(path);
                const QByteArray body =
                    path == "/v2/graphql" ? QByteArray("{\"data\":{\"mods\":{\"nodes\":[{\"modId\":12,\"name\":\"Sky\",\"version\":\"2\",\"downloads\":5,"
                                                       "\"thumbnailUrl\":\"https://x/y.png\"},{\"modId\":13,\"name\":\"Not for everyone\",\"adultContent\":true}]}}}")
                    : path.contains("download_link") ? "[{\"URI\":\"" + url + "/file/sky.zip\"}]"
                    : path.startsWith("/file/")      ? archive
                                                     : files;
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        QVERIFY(QDir().mkpath(dir.filePath("Alpha/BepInEx")));
        Backend backend(paths, dir.filePath("data"), true);
        backend.setNexusUrl(url);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "BepInEx", "", "alpha", ""));
        backend.setStoreSource("nexus");
        backend.refreshStore(true);
        QTRY_COMPARE(backend.storePackages().size(), 1); // The one for adults is left out
        const QVariantMap sky = backend.storePackages()[0].toMap();
        QCOMPARE(sky.value("iconUrl").toString(), QString("https://x/y.png"));
        QVERIFY(!sky.value("installed").toBool());

        backend.setNexusApiKey("secret");
        const auto file = [](int id, const QByteArray &kind, int time) {
            return "{\"file_id\":" + QByteArray::number(id) + ",\"category_name\":\"" + kind + "\",\"version\":\"1." + QByteArray::number(id)
                   + "\",\"uploaded_timestamp\":" + QByteArray::number(time) + "}";
        };
        files = "{\"files\":[" + file(33, "OLD_VERSION", 99) + "," + file(34, "MAIN", 10) + "," + file(35, "OPTIONAL", 50) + "]}";
        const auto install = [&] { backend.installNexusMod(sky.value("packageUrl").toString(), sky.value("fullName").toString(), "Sky"); };
        install();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.mods().size(), 1);
        QCOMPARE(backend.mods()[0].toMap().value("version").toString(), QString("1.34"));
        QVERIFY(backend.storePackages()[0].toMap().value("installed").toBool());

        // The next version says which file it replaces, so there is still one mod.
        files = "{\"files\":[" + file(40, "MAIN", 60) + "," + file(35, "OPTIONAL", 50) + "],\"file_updates\":[{\"old_file_id\":34,\"new_file_id\":38},"
                "{\"old_file_id\":38,\"new_file_id\":40}]}";
        install();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.mods().size(), 1);
        QCOMPARE(backend.mods()[0].toMap().value("version").toString(), QString("1.40"));

        // Only pages on Nexus itself.
        asked.clear();
        backend.installNexusMod("https://evil.example/www.nexusmods.com/alpha/mods/12", "x", "x");
        QVERIFY(!backend.busy() && asked.isEmpty());
    }

    void linuxGamesStartWithTheirLoader() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Vampires");
        QVERIFY(write(game + "/Vampires.exe", QByteArray("\x7f" "ELF\x02", 5)));
        QVERIFY(QDir().mkpath(game + "/Vampires_Data"));
        const QString loader = dir.filePath("loader");
        QVERIFY(write(loader + "/libdoorstop.so", "x"));
        QVERIFY(write(loader + "/run_bepinex.sh", "#!/bin/sh\necho \"$PWD $1\" > started\n"));
        QVERIFY(write(loader + "/BepInEx/core/BepInEx.dll", "x"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Vampires", game, "BepInEx", "", "vampires", ""));
        QCOMPARE(backend.setupStep(), QString("setup"));
        QVERIFY(backend.installLocalMod(loader));
        QCOMPARE(backend.setupStep(), QString("ready"));
        QVERIFY(QFileInfo(game + "/run_bepinex.sh").isExecutable());
        QCOMPARE(backend.protonReport().value("effectiveOverrides").toList().size(), 0);
        QCOMPARE(backend.protonReport().value("launchOption").toString(), QString("./run_bepinex.sh"));
        backend.launchWithMods();
        QTRY_COMPARE(read(game + "/started").trimmed(), QFileInfo(game).canonicalFilePath().toUtf8() + " ./Vampires.exe");
        QVERIFY(QFile::remove(game + "/started"));
        backend.launchOriginalGame();
        QVERIFY(!QFileInfo::exists(game + "/run_bepinex.sh"));

        // The newer kind of Unity game has to run through Proton.
        QVERIFY(write(game + "/GameAssembly.so", "x"));
        backend.rescanGames();
        QCOMPARE(backend.setupStep(), QString("unsupported"));
        QVERIFY(backend.unsupportedReason().contains("Proton"));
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
        const auto command = [&](const QStringList &words) {
            QProcess proc;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("HOME", dir.path());
            env.remove("XDG_DATA_HOME");
            proc.setProcessEnvironment(env);
            proc.start(MODBOX_BINARY, words + QStringList{"--data-dir", dir.filePath("data")});
            return proc.waitForFinished(10000) ? proc.exitCode() : -1;
        };
        QCOMPARE(command({"whatever"}), 1); // a mistyped command doesn't open the window
        QCOMPARE(command({"switch", "Hades", "Original"}), 0);
        QCOMPARE(Deployer(dir.filePath("data")).loadState("custom-hades").activeProfile, QString("Vanilla"));
        QCOMPARE(command({"switch", "Hades", "modded"}), 0);
        QCOMPARE(Deployer(dir.filePath("data")).loadState("custom-hades").activeProfile, QString("Default"));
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
        const QString file = dir.filePath("data/settings.json");
        const auto isPrivate = [&] {
            return QFileInfo::exists(file)
                   && !(QFile::permissions(file) & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther));
        };
        Backend(paths, dir.filePath("data")).setNexusApiKey("secret");
        QVERIFY(isPrivate());
        // Modbox 0.2.0 left it open to everyone.
        QVERIFY(QFile::setPermissions(file, QFile::permissions(file) | QFileDevice::ReadGroup | QFileDevice::ReadOther));
        QCOMPARE(Backend(paths, dir.filePath("data")).nexusApiKey(), QString("secret"));
        QVERIFY(isPrivate());
    }

    void aNewModboxVersionIsShownOnceItIsOut() {
        QTemporaryDir dir;
        QTcpServer github;
        QVERIFY(github.listen(QHostAddress::LocalHost));
        QByteArray answer = R"({"tag_name":"v99.1.0"})";
        int asked = 0;
        connect(&github, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = github.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&, socket] {
                socket->readAll();
                ++asked;
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
                socket->disconnectFromHost();
            });
        });
        int folder = 0;
        const auto open = [&](bool fresh) {
            auto backend = std::make_unique<Backend>(DiscoveryPaths{}, dir.filePath(QString::number(fresh ? ++folder : folder)));
            backend->setReleaseUrl("http://127.0.0.1:" + QString::number(github.serverPort()));
            return backend;
        };
        auto backend = open(true);
        QCOMPARE(backend->newVersion(), QString());
        backend->checkForNewVersion();
        QTRY_COMPARE(backend->newVersion(), QString("99.1.0"));

        // It remembers, and doesn't ask again the same day.
        backend = open(false);
        QCOMPARE(backend->newVersion(), QString("99.1.0"));
        backend->checkForNewVersion();
        backend->setLookForNewVersion(false);
        QCOMPARE(backend->newVersion(), QString());
        backend->setLookForNewVersion(true);
        QCOMPARE(backend->newVersion(), QString("99.1.0"));
        QTest::qWait(100);
        QCOMPARE(asked, 1);

        // Turned off, it never asks. This version, an older one and nonsense aren't news.
        backend = open(true);
        backend->setLookForNewVersion(false);
        backend->checkForNewVersion();
        QTest::qWait(100);
        QCOMPARE(asked, 1);
        for (const QByteArray &tag : {QByteArray("v" MODBOX_VERSION), QByteArray("v0.0.9"), QByteArray("v99.0 <b>"), QByteArray("v-99")}) {
            answer = "{\"tag_name\":\"" + tag + "\"}";
            const int before = asked;
            backend = open(true);
            backend->checkForNewVersion();
            QTRY_COMPARE(asked, before + 1);
            QTest::qWait(50);
            QCOMPARE(backend->newVersion(), QString());
        }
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

    void textReadsInEveryStockTheme() {
        QStringList problems;
        const QStringList keys{"accent", "background", "foreground", "lighter_background", "selection", "muted", "red", "green", "yellow"};
        const QStringList rows = QString::fromLatin1(stockThemes).split('\n', Qt::SkipEmptyParts);
        QVERIFY(rows.size() >= 24);
        for (const QString &row : rows) {
            const QStringList values = row.simplified().split(' ');
            QCOMPARE(values.size(), keys.size() + 1);
            QTemporaryDir dir;
            QVERIFY(QDir(dir.path()).mkpath("theme"));
            QByteArray toml;
            for (int i = 0; i < keys.size(); ++i)
                toml += keys[i].toLatin1() + " = \"" + values[i + 1].toLatin1() + "\"\n";
            QVERIFY(write(dir.path() + "/theme/colors.toml", toml));
            const Theme theme(dir.path());
            const QColor green = theme.colors().value("green").value<QColor>();

            const auto reads = [&](const char *what, const QColor &text, const QColor &surface, double least) {
                if (const double got = Theme::contrast(text, surface); got < least)
                    problems << QString("%1: %2 is %3 on %4, needs %5").arg(values[0], what).arg(got, 0, 'f', 2).arg(surface.name()).arg(least);
            };
            for (const QColor &surface : {theme.panel(), theme.background()}) {
                reads("secondaryText", theme.secondaryText(), surface, 4.5);
                reads("accentText", theme.accentText(), surface, 4.5);
                reads("foreground", theme.foreground(), surface, 4.5);
                reads("the edge of a button", theme.outline(), surface, 1.45);
            }
            // The badges, the message bar and the main button are filled.
            for (const char *fill : {"green", "yellow", "red", "accent", "selection"}) {
                const QColor surface = theme.colors().value(fill).value<QColor>();
                reads(fill, Theme::textOn(surface), surface, 4.5);
            }
            // ListRow.qml, BadgePill.qml and the header lay a little of one color over another.
            const auto tint = [](const QColor &base, const QColor &over, float part) {
                return QColor::fromRgbF(base.redF() + (over.redF() - base.redF()) * part, base.greenF() + (over.greenF() - base.greenF()) * part,
                                        base.blueF() + (over.blueF() - base.blueF()) * part);
            };
            for (const QColor &ground : {theme.panel(), theme.background()}) {
                const QColor picked = tint(ground, theme.accent(), .2f);
                reads("foreground on the picked row", Theme::readable(theme.foreground(), picked), picked, 4.5);
                reads("secondaryText on the picked row", Theme::readable(theme.secondaryText(), picked), picked, 4.5);
                reads("green on the picked row", Theme::readable(green, picked), picked, 4.5);
                reads("the mark of the picked row", theme.accent(), picked, 1.8);
                reads("foreground on a button", theme.foreground(), tint(ground, theme.foreground(), .14f), 4.5);
                const QColor pill = tint(ground, theme.foreground(), .09f);
                reads("a badge", Theme::readable(theme.secondaryText(), pill), pill, 4.5);
            }
            const QColor overPicture = tint(theme.background(), theme.light() ? Qt::black : Qt::white, theme.light() ? .07f : .13f);
            reads("the title over the picture", theme.foreground(), overPicture, 4.5);
            reads("secondaryText over the picture", Theme::readable(theme.secondaryText(), overPicture), overPicture, 4.5);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void textFromOutsideIsNeverRichText() {
        const QDir sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absoluteDir();
        QStringList found;
        for (const QFileInfo &file : sources.entryInfoList({"*.qml"}, QDir::Files))
            found << richTextLabels(file.filePath());
        QVERIFY2(found.isEmpty(), qPrintable("needs textFormat: Text.PlainText: " + found.join(", ")));

        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("Bad.qml"), "Label {\n    text: mod.name\n}\nLabel {\n    text: qsTr(\"}\")\n}\n"));
        QCOMPARE(richTextLabels(dir.filePath("Bad.qml")), QStringList{"Bad.qml:1"});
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

    void onlyTheMarkedModIsFlippedAndLoadersAskFirst() {
        AppWindow app;
        QVERIFY(app.addGame("Demo"));
        QVERIFY2(app.addMod("BepInEx_win_x64", {"winhttp.dll", "doorstop_config.ini", "BepInEx/core/BepInEx.Preloader.dll"}), qPrintable(app.backend.statusMessage()));
        QVERIFY2(app.addMod("BiggerBags", {"plugins/bags.dll"}), qPrintable(app.backend.statusMessage()));
        QVERIFY(app.show());
        QVERIFY(app.isOn("BepInEx win x64") && app.isOn("BiggerBags"));

        // Space used to flip the first mod, whatever the window was showing.
        QTest::keyClick(app.window, Qt::Key_3);
        QTest::keyClick(app.window, Qt::Key_Space);
        QTest::keyClick(app.window, Qt::Key_1);
        QTest::keyClick(app.window, Qt::Key_Space);
        QVERIFY(app.isOn("BepInEx win x64") && app.isOn("BiggerBags"));

        auto *list = app.find("modList");
        QVERIFY(list);
        list->forceActiveFocus();
        list->setProperty("currentIndex", 0);
        QTest::keyClick(app.window, Qt::Key_Down);
        QCOMPARE(list->property("currentIndex").toInt(), 1);
        QTest::keyClick(app.window, Qt::Key_Space);
        QVERIFY(!app.isOn("BiggerBags"));
        QCOMPARE(list->property("currentIndex").toInt(), 1); // Still the marked one
        QVERIFY(list->hasActiveFocus());
        QTest::keyClick(app.window, Qt::Key_Space);
        QVERIFY(app.isOn("BiggerBags"));

        // Nothing loads without the loader, so that one is a question. Enter says no.
        QObject *question = app.dialog("modQuestion");
        QVERIFY(question);
        QTest::keyClick(app.window, Qt::Key_Up);
        QTest::keyClick(app.window, Qt::Key_Space);
        QTRY_VERIFY(question->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY(!question->property("visible").toBool());
        QVERIFY(app.isOn("BepInEx win x64"));
        QTest::keyClick(app.window, Qt::Key_Delete);
        QTRY_VERIFY(question->property("opened").toBool());
        QMetaObject::invokeMethod(question, "submit");
        QTRY_VERIFY(!question->property("visible").toBool());
        QCOMPARE(app.backend.mods().size(), 1);
        QTRY_VERIFY(list->hasActiveFocus()); // Ready for the next key
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void aFormThatFailsKeepsWhatWasTyped() {
        AppWindow app;
        QVERIFY(app.addGame("Demo"));
        QVERIFY(app.show());
        QObject *form = app.dialog("addGameDialog");
        QObject *path = app.dialog("addPathField");
        QVERIFY(form && path);

        QTest::keyClick(app.window, Qt::Key_A);
        QTRY_VERIFY(form->property("opened").toBool());
        path->setProperty("text", app.dir.filePath("not there"));
        QMetaObject::invokeMethod(form, "submit");
        QTest::qWait(50);
        QVERIFY(form->property("opened").toBool());
        QCOMPARE(path->property("text").toString(), app.dir.filePath("not there"));
        QVERIFY(form->property("failed").toBool());
        QVERIFY(!app.backend.statusMessage().isEmpty());

        QVERIFY(QDir().mkpath(app.dir.filePath("Little Game")));
        path->setProperty("text", app.dir.filePath("Little Game"));
        QMetaObject::invokeMethod(form, "submit");
        QTRY_VERIFY(!form->property("visible").toBool());
        QCOMPARE(app.backend.currentGame().value("title").toString(), QString("Little Game"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void theArrowsStayOnTheGamesInView() {
        AppWindow app;
        QVERIFY(app.addGame("Alpha"));
        QVERIFY(app.addGame("Beta"));
        QVERIFY(app.addGame("Zeta", "Generic", "")); // No site has mods for it, so it's in the folded group
        app.backend.selectGameById(app.backend.moddableGames()[0].toMap().value("id").toString());
        QCOMPARE(app.backend.moddableGames().size(), 2);
        QVERIFY(app.show());

        for (int i = 0; i < 4; ++i)
            QTest::keyClick(app.window, Qt::Key_Down);
        QCOMPARE(app.backend.currentGame().value("title").toString(), QString("Beta"));
        for (int i = 0; i < 4; ++i)
            QTest::keyClick(app.window, Qt::Key_Up);
        QCOMPARE(app.backend.currentGame().value("title").toString(), QString("Alpha"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void picturesFromStrangersOnlyComeOverHttps() {
        QTemporaryDir dir;
        Theme theme{dir.path()};
        QQmlEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        QQmlComponent component(&engine, QUrl("qrc:/Picture.qml"));
        const std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QObject *image = object->findChild<QObject *>("picture");
        QVERIFY(image);
        QVERIFY(image->property("asynchronous").toBool());
        QVERIFY(image->property("sourceSize").toSize().width() <= 128);

        for (const char *refused : {"http://example.org/a.png", "file:///etc/passwd", "data:image/png;base64,AAAA", "/etc/passwd", "qrc:/modbox.svg", "ftp://example.org/a.png"}) {
            object->setProperty("url", refused);
            QVERIFY2(image->property("source").toUrl().isEmpty(), refused);
        }
        object->setProperty("url", "https://127.0.0.1:1/a.png");
        QCOMPARE(image->property("source").toUrl(), QUrl("https://127.0.0.1:1/a.png"));
        object->setProperty("wanted", false);
        QVERIFY(image->property("source").toUrl().isEmpty());

        // A cover's path can hold anything a file name can.
        const QString path = dir.filePath("100% #1? cover.png");
        QImage cover(300, 450, QImage::Format_RGB32);
        cover.fill(Qt::red);
        QVERIFY(cover.save(path));
        object->setProperty("path", path);
        object->setProperty("wanted", true);
        QTRY_COMPARE(image->property("status").toInt(), 1); // Image.Ready
        QCOMPARE(image->property("source").toUrl().toLocalFile(), path);
        QCOMPARE(image->property("implicitWidth").toInt(), 72);
    }

    void onlyCoversNearTheViewLoad() {
        AppWindow app;
        const QString cover = app.dir.filePath("cover.png");
        QImage image(60, 90, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(cover));
        QJsonArray games;
        for (int i = 0; i < 200; ++i) {
            QVERIFY(QDir(app.dir.path()).mkpath(QString("games/%1").arg(i)));
            games << QJsonObject{{"id", QString("custom-%1").arg(i)}, {"title", QString("Game %1").arg(i, 3, 10, QChar('0'))}, {"source", "Custom"},
                                 {"installPath", app.dir.filePath(QString("games/%1").arg(i))}, {"loaderType", "BepInEx"},
                                 {"thunderstoreSlug", "demo"}, {"coverPath", cover}};
        }
        QVERIFY(write(app.dir.filePath("custom.json"), QJsonDocument(games).toJson()));
        app.backend.rescanGames();
        QTRY_COMPARE(app.backend.moddableGames().size(), 200);
        QVERIFY(app.show());

        QQuickItem *list = app.find("gameList");
        QVERIFY(list);
        const auto loading = [&] {
            int count = 0;
            QList<QQuickItem *> items{list};
            while (!items.isEmpty()) {
                QQuickItem *next = items.takeLast();
                items << next->childItems();
                count += next->objectName() == "picture" && !next->property("source").toUrl().isEmpty();
            }
            return count;
        };
        QTRY_VERIFY(loading() > 5);
        QVERIFY2(loading() < 40, qPrintable(QString::number(loading())));
        list->setProperty("contentY", 6000);
        QTRY_VERIFY(loading() > 5);
        QVERIFY2(loading() < 40, qPrintable(QString::number(loading())));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void movingAModTakesTheMarkAlong() {
        AppWindow app;
        QVERIFY(app.addGame("Demo"));
        for (const QString name : {"Alpha", "Bravo", "Charlie", "Delta", "Echo", "Foxtrot"})
            QVERIFY(app.addMod(name, {name + ".dll"}));
        QVERIFY(app.show());
        const auto order = [&] {
            QString letters;
            for (const QVariant &mod : app.backend.mods())
                letters += mod.toMap().value("name").toString().at(0);
            return letters;
        };
        QCOMPARE(order(), QString("ABCDEF"));
        QQuickItem *list = app.find("modList");
        QVERIFY(list);
        list->forceActiveFocus();
        list->setProperty("currentIndex", 0);

        QTest::keyClick(app.window, Qt::Key_Up, Qt::AltModifier); // Already at the top
        QCOMPARE(order(), QString("ABCDEF"));
        QTest::keyClick(app.window, Qt::Key_Down, Qt::AltModifier);
        QTest::keyClick(app.window, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(order(), QString("BCADEF"));
        QCOMPARE(list->property("currentIndex").toInt(), 2);

        // While searching, the list is only a part of the order, so nothing moves.
        QQuickItem *filter = app.find("modFilter");
        QVERIFY(filter && filter->isVisible());
        filter->setProperty("text", "a"); // Bravo, Charlie, Alpha, Delta
        QTRY_COMPARE(list->property("count").toInt(), 4);
        list->forceActiveFocus();
        QTest::keyClick(app.window, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(order(), QString("BCADEF"));
        filter->setProperty("text", "nothing like it");
        QTRY_COMPARE(list->property("count").toInt(), 0);
        QVERIFY(filter->isVisible());

        // Another game starts without the search.
        QVERIFY(app.addGame("Other"));
        QTRY_COMPARE(filter->property("text").toString(), QString());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void thePickedModSiteStaysForThisGame() {
        AppWindow app;
        app.backend.setThunderstoreUrl("http://127.0.0.1:1");
        app.backend.setNexusUrl("http://127.0.0.1:1");
        for (const QString name : {"Alpha", "Beta"}) {
            QVERIFY(QDir().mkpath(app.dir.filePath(name)));
            QVERIFY(app.backend.addCustomGame(name, app.dir.filePath(name), "BepInEx", name.toLower(), name.toLower(), ""));
        }
        QVERIFY(QDir().mkpath(app.dir.filePath("Gamma")));
        QVERIFY(app.backend.addCustomGame("Gamma", app.dir.filePath("Gamma"), "BepInEx", "", "gamma", ""));
        app.backend.selectGameById("custom-alpha");
        QVERIFY(app.show());
        QTest::keyClick(app.window, Qt::Key_2);
        QTRY_COMPARE(app.backend.storeSource(), QString("thunderstore"));

        QQuickItem *nexus = app.find("nexusSegment");
        QVERIFY(nexus && nexus->isVisible());
        nexus->forceActiveFocus();
        QTest::keyClick(app.window, Qt::Key_Return);
        QCOMPARE(app.backend.storeSource(), QString("nexus"));
        QVERIFY(app.addMod("Sky", {"sky.dll"})); // Tells the window that the selection may have changed
        app.window->setProperty("mode", 0);
        app.window->setProperty("mode", 1);
        QCOMPARE(app.backend.storeSource(), QString("nexus"));

        app.backend.selectGameById("custom-beta");
        QCOMPARE(app.backend.storeSource(), QString("thunderstore"));
        app.backend.selectGameById("custom-gamma"); // Only Nexus has it
        QCOMPARE(app.backend.storeSource(), QString("nexus"));
        QVERIFY(!app.find("nexusSegment") || !app.find("nexusSegment")->isVisible());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void theLinkQuestionNamesTheModItWouldAdd() {
        AppWindow app;
        QVERIFY(QDir().mkpath(app.dir.filePath("Alpha")));
        QVERIFY(app.backend.addCustomGame("Alpha", app.dir.filePath("Alpha"), "BepInEx", "", "alpha", ""));
        QTcpServer nexus;
        QVERIFY(nexus.listen(QHostAddress::LocalHost));
        connect(&nexus, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = nexus.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [socket] {
                const QByteArray body = socket->readAll().contains("/mods/1.json") ? "{\"name\":\"First\"}" : "{\"name\":\"Second\"}";
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        app.backend.setNexusUrl("http://127.0.0.1:" + QString::number(nexus.serverPort()));
        app.backend.setNexusApiKey("secret");
        QVERIFY(app.show());
        QObject *question = app.dialog("linkDialog");
        QVERIFY(question);

        app.backend.handleNxmLink("nxm://alpha/mods/1/files/2?key=k&expires=9");
        QTRY_VERIFY(question->property("opened").toBool());
        QCOMPARE(question->property("title").toString(), QString("Add First to Alpha?"));
        app.backend.handleNxmLink("nxm://alpha/mods/3/files/4?key=k&expires=9");
        QTRY_COMPARE(question->property("title").toString(), QString("Add Second to Alpha?"));
        QVERIFY(question->property("opened").toBool());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!question->property("visible").toBool());
        QVERIFY(app.backend.pendingLink().isEmpty());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void longMessagesAreShownWhole() {
        AppWindow app;
        QVERIFY(app.addGame("Demo"));
        QVERIFY(app.show());
        app.window->resize(640, 400);
        QVERIFY(!app.backend.installLocalMod(app.dir.filePath("a folder with a rather long name/and one more inside it/mod.zip")));
        auto *text = app.find("statusText");
        QVERIFY(text);
        QTRY_VERIFY(text->property("lineCount").toInt() > 1);
        QVERIFY(!text->property("truncated").toBool());
        QVERIFY(text->height() >= text->implicitHeight());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void fomodParsesValidatesAssemblesAndRemembersChoices() {
        QTemporaryDir dir;
        const QString srcRoot = dir.filePath("fomod-src");
        QVERIFY(write(srcRoot + "/base/Core.dll", "core"));
        QVERIFY(write(srcRoot + "/hd/Textures.dds", "hd-tex"));
        QVERIFY(write(srcRoot + "/lite/Textures.dds", "lite-tex"));
        QVERIFY(write(srcRoot + "/patch/Extra.cfg", "patch-cfg"));
        QVERIFY(write(srcRoot + "/cond/Bonus.txt", "bonus"));
        QVERIFY(write(srcRoot + "/fomod/preview.png", "pngbytes"));
        QVERIFY(write(dir.filePath("outside.txt"), "secret"));

        const QByteArray infoXml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<fomod><Name>Visual Overhaul</Name><Author>Modder</Author><Version>2.1.0</Version></fomod>\n";
        QVERIFY(write(srcRoot + "/fomod/info.xml", infoXml));

        const QByteArray configXml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<config>\n"
            "  <moduleName>Visual Overhaul</moduleName>\n"
            "  <requiredInstallFiles>\n"
            "    <folder source=\"base\" destination=\"plugins\" priority=\"0\" />\n"
            "    <file source=\"../outside.txt\" destination=\"plugins/escaped.txt\" />\n"
            "    <file source=\"base/Core.dll\" destination=\"../../evil.dll\" />\n"
            "  </requiredInstallFiles>\n"
            "  <installSteps order=\"Explicit\">\n"
            "    <installStep name=\"Quality\">\n"
            "      <optionalFileGroups order=\"Explicit\">\n"
            "        <group name=\"Texture Pack\" type=\"SelectExactlyOne\">\n"
            "          <plugins order=\"Explicit\">\n"
            "            <plugin name=\"Lite\">\n"
            "              <description>Light textures.</description>\n"
            "              <image path=\"../outside.txt\" />\n"
            "              <files><folder source=\"lite\" destination=\"plugins\" /></files>\n"
            "              <conditionFlags><flag name=\"Quality\">Lite</flag></conditionFlags>\n"
            "              <typeDescriptor><type name=\"Recommended\" /></typeDescriptor>\n"
            "            </plugin>\n"
            "            <plugin name=\"HD\">\n"
            "              <description>High resolution textures.</description>\n"
            "              <image path=\"fomod\\preview.png\" />\n"
            "              <files><folder source=\"hd\" destination=\"plugins\" /></files>\n"
            "              <conditionFlags><flag name=\"Quality\">HD</flag></conditionFlags>\n"
            "              <typeDescriptor><type name=\"Optional\" /></typeDescriptor>\n"
            "            </plugin>\n"
            "          </plugins>\n"
            "        </group>\n"
            "      </optionalFileGroups>\n"
            "    </installStep>\n"
            "    <installStep name=\"HD Extras\">\n"
            "      <visible operator=\"And\"><flagDependency flag=\"Quality\" value=\"HD\" /></visible>\n"
            "      <optionalFileGroups order=\"Explicit\">\n"
            "        <group name=\"Patches\" type=\"SelectAny\">\n"
            "          <plugins order=\"Explicit\">\n"
            "            <plugin name=\"Extra Patch\">\n"
            "              <description>Adds Extra.cfg</description>\n"
            "              <files><folder source=\"patch\" destination=\"config\" /></files>\n"
            "              <typeDescriptor><type name=\"Optional\" /></typeDescriptor>\n"
            "            </plugin>\n"
            "          </plugins>\n"
            "        </group>\n"
            "      </optionalFileGroups>\n"
            "    </installStep>\n"
            "  </installSteps>\n"
            "  <conditionalFileInstalls>\n"
            "    <patterns>\n"
            "      <pattern>\n"
            "        <dependencies operator=\"And\"><flagDependency flag=\"Quality\" value=\"HD\" /></dependencies>\n"
            "        <files><file source=\"cond/Bonus.txt\" destination=\"plugins/Bonus.txt\" /></files>\n"
            "      </pattern>\n"
            "    </patterns>\n"
            "  </conditionalFileInstalls>\n"
            "</config>\n";
        QVERIFY(write(srcRoot + "/fomod/ModuleConfig.xml", configXml));

        const QString zipPath = dir.filePath("VisualOverhaul.zip");
        QCOMPARE(QProcess::execute("bsdtar", {"-a", "-cf", zipPath, "-C", srcRoot, "."}), 0);
        QVERIFY(FomodInstaller::hasFomod(FomodInstaller::listArchive(zipPath)));

        FomodConfig cfg;
        QString err;
        QVERIFY2(FomodInstaller::parse(srcRoot, &cfg, &err), qPrintable(err));
        QCOMPARE(cfg.moduleName, QString("Visual Overhaul"));
        QCOMPARE(cfg.moduleAuthor, QString("Modder"));
        QCOMPARE(cfg.moduleVersion, QString("2.1.0"));
        QCOMPARE(cfg.steps.size(), 2);
        // Unsafe image path outside root is rejected; safe relative path inside root resolves.
        QVERIFY(FomodInstaller::resolveImagePath(cfg, cfg.steps[0].groups[0].plugins[0].imagePath).isEmpty());
        QVERIFY(FomodInstaller::resolveImagePath(cfg, cfg.steps[0].groups[0].plugins[1].imagePath).endsWith("/fomod/preview.png"));

        // Default selection chooses Recommended ("Lite"), which hides step 2 ("HD Extras").
        const auto defaults = FomodInstaller::defaultSelections(cfg);
        QCOMPARE(FomodInstaller::visibleSteps(cfg, defaults), QList<int>({0}));

        // Headless Deployer::installFromPath uses defaults and never puts fomod/ or traversal targets into the game.
        const QString headlessGameDir = dir.filePath("HeadlessGame");
        QVERIFY(QDir().mkpath(headlessGameDir));
        GameEntry headlessGame;
        headlessGame.id = "custom-headless";
        headlessGame.title = "Headless";
        headlessGame.installPath = headlessGameDir;
        headlessGame.loaderType = "BepInEx";
        Deployer headlessDeployer(dir.filePath("headless-data"));
        ModEntry headlessInstalled;
        QVERIFY2(headlessDeployer.installFromPath(headlessGame, "Default", zipPath, ModEntry{}, &headlessInstalled, &err), qPrintable(err));
        QVERIFY(headlessDeployer.deployProfile(headlessGame, "Default").ok);
        QCOMPARE(read(headlessGameDir + "/BepInEx/plugins/Textures.dds"), QByteArray("lite-tex"));
        QCOMPARE(read(headlessGameDir + "/BepInEx/plugins/Core.dll"), QByteArray("core"));
        QVERIFY(!QFileInfo::exists(headlessGameDir + "/BepInEx/plugins/Bonus.txt"));
        QVERIFY(!QFileInfo::exists(headlessGameDir + "/fomod"));
        QVERIFY(!QFileInfo::exists(headlessGameDir + "/BepInEx/plugins/escaped.txt"));
        QVERIFY(!QFileInfo::exists(dir.filePath("evil.dll")));

        // Interactive Backend wizard: pick HD -> Step 2 appears -> select Extra Patch -> install -> verify -> re-open remembers choices.
        AppWindow app;
        QVERIFY(app.addGame("InteractiveGame", "BepInEx"));
        QVERIFY(app.show());
        QObject *dialog = app.dialog("fomodDialog");
        QVERIFY(dialog);

        QVERIFY(app.backend.installLocalMod(zipPath));
        QVERIFY(app.backend.fomodActive());
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(app.backend.fomodState().value("stepCount").toInt(), 1);

        // Switch from Lite (0) to HD (1): step 2 becomes visible.
        app.backend.setFomodOption(0, 1, true);
        QCOMPARE(app.backend.fomodState().value("stepCount").toInt(), 2);
        QCOMPARE(app.backend.fomodState().value("isLastStep").toBool(), false);
        app.backend.fomodNext();
        QCOMPARE(app.backend.fomodState().value("stepIndex").toInt(), 1);
        QCOMPARE(app.backend.fomodState().value("isLastStep").toBool(), true);
        app.backend.setFomodOption(0, 0, true); // Enable Extra Patch
        app.backend.confirmFomodInstall();

        QVERIFY(!app.backend.fomodActive());
        QTRY_VERIFY(!dialog->property("opened").toBool());
        const QString gameDir = app.dir.filePath("InteractiveGame");
        QCOMPARE(read(gameDir + "/BepInEx/plugins/Textures.dds"), QByteArray("hd-tex"));
        QCOMPARE(read(gameDir + "/BepInEx/plugins/Bonus.txt"), QByteArray("bonus"));
        QCOMPARE(read(gameDir + "/BepInEx/config/Extra.cfg"), QByteArray("patch-cfg"));
        QVERIFY(!QFileInfo::exists(gameDir + "/BepInEx/plugins/.modbox-fomod.json"));

        // Reinstalling the same FOMOD pre-selects HD + Extra Patch automatically!
        QVERIFY(app.backend.installLocalMod(zipPath));
        QVERIFY(app.backend.fomodActive());
        QCOMPARE(app.backend.fomodState().value("stepCount").toInt(), 2);
        const QVariantList step1Plugins = app.backend.fomodState().value("groups").toList().first().toMap().value("plugins").toList();
        QCOMPARE(step1Plugins[1].toMap().value("selected").toBool(), true);
        app.backend.cancelFomodInstall();
        QVERIFY(!app.backend.fomodActive());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void gdWeaveLoaderAndModsWorkEndToEnd() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("Webfishing");
        QVERIFY(write(gameDir + "/webfishing.exe", peHeader(0x8664)));
        const QString prefix = dir.filePath("pfx");
        QVERIFY(write(prefix + "/user.reg", "WINE REGISTRY Version 2\n"));

        GameEntry game;
        game.id = "steam-3146520";
        game.appId = "3146520";
        game.title = "WEBFISHING";
        game.installPath = gameDir;
        game.protonPrefix = prefix;
        game.isProton = true;
        GameDiscovery::enrichMetadata(&game);
        QCOMPARE(game.loaderType, QString("GDWeave"));
        QVERIFY(game.missingLoader.isEmpty());
        QVERIFY(game.modsAvailable);
        QCOMPARE(StoreClient::gdWeavePackage().fullName, QString("NotNet-GDWeave"));

        // Stage GDWeave loader + Thunderstore mod + loose mod.
        const QString loaderSrc = dir.filePath("loader-src");
        QVERIFY(write(loaderSrc + "/winmm.dll", "proxy"));
        QVERIFY(write(loaderSrc + "/GDWeave/core/GDWeave.dll", "core"));
        const QString modSrc = dir.filePath("lure-src");
        QVERIFY(write(modSrc + "/GDWeave/mods/Sulayre.Lure/Sulayre.Lure.dll", "lure-dll"));
        QVERIFY(write(modSrc + "/GDWeave/mods/Sulayre.Lure/manifest.json", "{\"Id\":\"Sulayre.Lure\"}"));
        const QString looseSrc = dir.filePath("loose-src");
        QVERIFY(write(looseSrc + "/CoolMod.pck", "pck"));
        QVERIFY(write(looseSrc + "/manifest.json", "{\"Id\":\"CoolMod\"}"));

        Deployer deployer(dir.filePath("data"));
        ModEntry hint, installedLoader;
        hint.id = "NotNet-GDWeave";
        hint.name = "GDWeave";
        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", loaderSrc, hint, &installedLoader, &err), qPrintable(err));
        QCOMPARE(StoreClient::loaderFamily(installedLoader), QString("gdweave"));
        QVERIFY2(deployer.installFromPath(game, "Default", modSrc, ModEntry{}, nullptr, &err), qPrintable(err));
        QVERIFY2(deployer.installFromPath(game, "Default", looseSrc, ModEntry{}, nullptr, &err), qPrintable(err));

        const DeployResult res = deployer.deployProfile(game, "Default", true);
        QVERIFY2(res.ok, qPrintable(res.message));
        QVERIFY(QFileInfo(gameDir + "/winmm.dll").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/GDWeave/core/GDWeave.dll").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/GDWeave/mods/Sulayre.Lure/Sulayre.Lure.dll").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/GDWeave/mods/Sulayre.Lure/manifest.json").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/GDWeave/mods/loose-src/CoolMod.pck").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/GDWeave/mods/loose-src/manifest.json").isSymLink());
        QCOMPARE(GameDiscovery::detectLoaderType(gameDir, "WEBFISHING"), QString("GDWeave"));

        const GameModState state = deployer.loadState(game.id);
        const ProtonReport report = ProtonBridge::inspect(game, *state.findProfile("Default"), dir.filePath("data"));
        QVERIFY(report.effectiveOverrides.contains("winmm=n,b"));
        QVERIFY(report.prefixPatched);

        QVERIFY(deployer.undeploy(game, true).ok);
        QVERIFY(!QFileInfo::exists(gameDir + "/winmm.dll"));
        QVERIFY(!QFileInfo::exists(gameDir + "/GDWeave"));
    }

    void creationEngineRoutesDataAndPreservesUserPluginsTxt() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("SkyrimSE");
        QVERIFY(write(gameDir + "/SkyrimSE.exe", peHeader(0x8664)));
        QVERIFY(write(gameDir + "/Data/Skyrim.esm", "master"));
        const QString prefix = dir.filePath("pfx");
        const QString pluginsPath = prefix + "/drive_c/users/steamuser/AppData/Local/Skyrim Special Edition/plugins.txt";
        QVERIFY(write(prefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        QVERIFY(write(pluginsPath, "# User comment\r\n*UserOwnMod.esp\r\nDisabledMod.esp\r\n"));

        GameEntry game;
        game.id = "steam-489830";
        game.appId = "489830";
        game.title = "Skyrim Special Edition";
        game.installPath = gameDir;
        game.protonPrefix = prefix;
        game.isProton = true;
        GameDiscovery::enrichMetadata(&game);
        QCOMPARE(game.loaderType, QString("CreationEngine"));
        QVERIFY(game.missingLoader.isEmpty());
        QVERIFY(game.modsAvailable);

        const QString modA = dir.filePath("mod-a");
        QVERIFY(write(modA + "/meshes/sword.nif", "mesh"));
        QVERIFY(write(modA + "/CoolQuest.esp", "esp"));
        QVERIFY(write(modA + "/skse64_loader.exe", "loader"));
        const QString modB = dir.filePath("mod-b");
        QVERIFY(write(modB + "/Data/DisabledMod.esp", "esp2"));
        QVERIFY(write(modB + "/Data/Extra.esl", "esl"));

        Deployer deployer(dir.filePath("data"));
        QString err;
        QVERIFY2(deployer.installFromPath(game, "Default", modA, ModEntry{}, nullptr, &err), qPrintable(err));
        QVERIFY2(deployer.installFromPath(game, "Default", modB, ModEntry{}, nullptr, &err), qPrintable(err));
        QVERIFY2(deployer.deployProfile(game, "Default").ok, "deploy CreationEngine failed");

        QVERIFY(QFileInfo(gameDir + "/Data/meshes/sword.nif").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/Data/CoolQuest.esp").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/Data/DisabledMod.esp").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/Data/Extra.esl").isSymLink());
        QVERIFY(QFileInfo(gameDir + "/skse64_loader.exe").isSymLink());

        const QString deployedPlugins = QString::fromUtf8(read(pluginsPath));
        QVERIFY2(deployedPlugins.contains("# User comment"), qPrintable(deployedPlugins));
        QVERIFY2(deployedPlugins.contains("*UserOwnMod.esp"), qPrintable(deployedPlugins));
        QVERIFY2(deployedPlugins.contains("*DisabledMod.esp"), qPrintable(deployedPlugins));
        QVERIFY2(deployedPlugins.contains("*Extra.esl"), qPrintable(deployedPlugins));
        QVERIFY2(deployedPlugins.contains("*CoolQuest.esp"), qPrintable(deployedPlugins));
        QVERIFY(deployedPlugins.indexOf("*Extra.esl") < deployedPlugins.indexOf("*CoolQuest.esp"));

        // Simulate the game or user adding another plugin line while mods are deployed.
        QVERIFY(write(pluginsPath, deployedPlugins.toUtf8() + "*AddedByGame.esp\r\n"));

        // Undeploying removes ONLY Modbox's lines and restores DisabledMod.esp while keeping user/game lines!
        QVERIFY(deployer.undeploy(game).ok);
        const QString restoredPlugins = QString::fromUtf8(read(pluginsPath));
        QVERIFY2(restoredPlugins.contains("# User comment"), qPrintable(restoredPlugins));
        QVERIFY2(restoredPlugins.contains("*UserOwnMod.esp"), qPrintable(restoredPlugins));
        QVERIFY2(restoredPlugins.contains("*AddedByGame.esp"), qPrintable(restoredPlugins));
        QVERIFY2(restoredPlugins.contains("\nDisabledMod.esp") || restoredPlugins.startsWith("DisabledMod.esp"), qPrintable(restoredPlugins));
        QVERIFY(!restoredPlugins.contains("*DisabledMod.esp"));
        QVERIFY(!restoredPlugins.contains("CoolQuest.esp"));
        QVERIFY(!restoredPlugins.contains("Extra.esl"));

        // Fallout New Vegas uses plain names (no '*') and removes plugins.txt if Modbox created it from scratch.
        const QString fnvDir = dir.filePath("FNV");
        QVERIFY(write(fnvDir + "/Data/FalloutNV.esm", "fnv"));
        const QString fnvPrefix = dir.filePath("fnv-pfx");
        QVERIFY(QDir().mkpath(fnvPrefix + "/drive_c/users/steamuser/AppData/Local"));
        QVERIFY(write(fnvPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        GameEntry fnv;
        fnv.id = "steam-22380";
        fnv.appId = "22380";
        fnv.title = "Fallout New Vegas";
        fnv.installPath = fnvDir;
        fnv.protonPrefix = fnvPrefix;
        GameDiscovery::enrichMetadata(&fnv);
        QCOMPARE(fnv.loaderType, QString("CreationEngine"));
        const QString fnvMod = dir.filePath("fnv-mod");
        QVERIFY(write(fnvMod + "/DesertFix.esp", "esp"));
        QVERIFY2(deployer.installFromPath(fnv, "Default", fnvMod, ModEntry{}, nullptr, &err), qPrintable(err));
        QVERIFY(deployer.deployProfile(fnv, "Default").ok);
        const QString fnvPluginsPath = fnvPrefix + "/drive_c/users/steamuser/AppData/Local/FalloutNV/plugins.txt";
        const QString fnvText = QString::fromUtf8(read(fnvPluginsPath));
        QVERIFY2(fnvText.contains("DesertFix.esp") && !fnvText.contains("*DesertFix.esp"), qPrintable(fnvText));
        QVERIFY(deployer.undeploy(fnv).ok);
        QVERIFY(!QFileInfo::exists(fnvPluginsPath));
    }

    void optionsOnlyInstallWhatFitsTheGame() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-489830";
        game.appId = "489830";
        game.title = "Skyrim";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.installPath + "/Data/Skyrim.esm", "master"));
        QVERIFY(write(game.installPath + "/Data/ByHand.esp", "own, and turned off"));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        const Deployer deployer(dir.filePath("data"));
        QString err;
        const auto add = [&](const QString &name, const QByteArray &config, const QStringList &files) {
            const QString folder = dir.filePath("src/" + name);
            QDir(folder).removeRecursively();
            if (!config.isEmpty())
                write(folder + "/fomod/ModuleConfig.xml", "<config><moduleName>" + name.toUtf8() + "</moduleName>" + config + "</config>");
            for (const QString &file : files)
                write(folder + "/" + file, file.toUtf8());
            ModEntry hint;
            hint.id = hint.name = name;
            ModEntry mod;
            return deployer.installFromPath(game, "Default", folder, hint, &mod, &err) ? mod.files : QStringList();
        };
        QVERIFY(!add("Other", {}, {"Other.esp"}).isEmpty());

        // A patch for a mod that isn't there would stop the game from starting.
        const auto when = [](const QByteArray &file, const QByteArray &state, const QByteArray &gives) {
            return "<pattern><dependencies><fileDependency file=\"" + file + "\" state=\"" + state + "\"/></dependencies><files><file source=\"p/"
                   + gives + "\" destination=\"" + gives + "\"/></files></pattern>";
        };
        const QStringList parts{"p/HasSkyrim.esp", "p/HasOther.esp", "p/HasNothere.esp", "p/NoNothere.esp", "p/OffByHand.esp", "p/OnByHand.esp"};
        const QByteArray patches = "<conditionalFileInstalls><patterns>" + when("Skyrim.esm", "Active", "HasSkyrim.esp") + when("other.ESP", "Active", "HasOther.esp")
                                   + when("Nothere.esp", "Active", "HasNothere.esp") + when("Nothere.esp", "Missing", "NoNothere.esp")
                                   + when("ByHand.esp", "Inactive", "OffByHand.esp") + when("ByHand.esp", "Active", "OnByHand.esp") + "</patterns></conditionalFileInstalls>";
        QCOMPARE(add("Patches", patches, parts), QStringList({"Data/HasOther.esp", "Data/HasSkyrim.esp", "Data/NoNothere.esp", "Data/OffByHand.esp"}));

        // What is picked by itself can depend on the other mods too. What was picked by hand stays, also without the window.
        const auto option = [](const QByteArray &name, const QByteArray &type) {
            return "<plugin name=\"" + name + "\"><files><file source=\"" + name + ".esp\" destination=\"" + name + ".esp\"/></files><typeDescriptor>" + type + "</typeDescriptor></plugin>";
        };
        const QByteArray choice = "<installSteps><installStep name=\"One\"><optionalFileGroups><group name=\"Size\" type=\"SelectExactlyOne\"><plugins order=\"Explicit\">"
            + option("Small", "<type name=\"Optional\"/>")
            + option("Fits", "<dependencyType><defaultType name=\"NotUsable\"/><patterns><pattern><dependencies><fileDependency file=\"Other.esp\" state=\"Active\"/></dependencies>"
                             "<type name=\"Recommended\"/></pattern></patterns></dependencyType>")
            + option("Big", "<type name=\"Optional\"/>") + "</plugins></group></optionalFileGroups></installStep></installSteps>";
        const QStringList sizes{"Small.esp", "Fits.esp", "Big.esp"};
        QCOMPARE(add("Sizes", choice, sizes), QStringList{"Data/Fits.esp"});
        const QString staged = deployer.loadState(game.id).findProfile("Default")->mods.last().stagingPath;
        QJsonObject saved = FomodInstaller::savedChoices(staged);
        FomodInstaller::saveChoices(staged, QJsonDocument::fromJson(QJsonDocument(saved).toJson().replace("Fits", "Big")).object());
        QCOMPARE(add("Sizes", choice, sizes), QStringList{"Data/Big.esp"});
        QCOMPARE(add("Sizes", choice, sizes), QStringList{"Data/Big.esp"});

        // Neither of these may take Modbox or the disk down.
        const int deep = 100000;
        QVERIFY(add("Deep", "<moduleDependencies>" + QByteArray("<dependencies>").repeated(deep) + QByteArray("</dependencies>").repeated(deep) + "</moduleDependencies>", {"a.esp"}).isEmpty());
        QVERIFY(!err.isEmpty());
        QVERIFY(write(dir.filePath("src/Copies/big/x.bin"), QByteArray(8 << 20, 'x')));
        QByteArray rules;
        for (int i = 0; i < 100; ++i)
            rules += "<folder source=\"big\" destination=\"c" + QByteArray::number(i) + "\"/>";
        QVERIFY(write(dir.filePath("src/Copies/fomod/ModuleConfig.xml"), "<config><requiredInstallFiles>" + rules + "</requiredInstallFiles></config>"));
        QVERIFY(!deployer.installFromPath(game, "Default", dir.filePath("src/Copies"), ModEntry{}, nullptr, &err));
        QVERIFY2(err.contains("far more than it should"), qPrintable(err));

        // Files that differ only in upper and lower case are one file to the game: the later one wins.
        QVERIFY(write(dir.filePath("case/core/Meshes/A.nif"), "low"));
        QVERIFY(write(dir.filePath("case/hd/meshes/a.nif"), "high"));
        QVERIFY(write(dir.filePath("case/fomod/ModuleConfig.xml"), "<config><requiredInstallFiles><folder source=\"core\" destination=\"\" priority=\"0\"/>"
                                                                    "<folder source=\"hd\" destination=\"\" priority=\"5\"/><file source=\"gone.esp\"/></requiredInstallFiles></config>"));
        FomodConfig config;
        QStringList missing;
        QVERIFY(FomodInstaller::parse(dir.filePath("case"), &config, &err));
        QVERIFY2(FomodInstaller::assemble(config, {}, dir.filePath("out"), &err, &missing), qPrintable(err));
        QCOMPARE(read(dir.filePath("out/Meshes/A.nif")), QByteArray("high"));
        QVERIFY(!QFileInfo::exists(dir.filePath("out/meshes")));
        QCOMPARE(missing, QStringList{"gone.esp"});
    }

    void epicsOwnLauncherShowsItsGames() {
        QTemporaryDir dir;
        const QString epic = dir.filePath("eglv2"), games = dir.filePath("Games");
        const auto line = [](const QString &id, const QString &app, const QString &folder, const QJsonObject &more = {}) {
            QJsonObject o{{"installationId", id}, {"namespace", "ns" + app}, {"itemId", "item" + app}, {"artifactId", app}, {"dir", folder},
                          {"platform", "Windows"}, {"version", "1.0"}, {"launchExecutable", "Game.exe"}};
            for (auto it = more.begin(); it != more.end(); ++it)
                o.insert(it.key(), it.value());
            return QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n";
        };
        QVERIFY(write(games + "/FalloutNewVegas/Fallout New Vegas English/Data/FalloutNV.esm", "master"));
        QVERIFY(write(games + "/Other/Game.exe", "exe"));
        QVERIFY(write(games + "/Addon/a", "a"));
        QVERIFY(write(games + "/Half/a", "a"));
        QVERIFY(QDir().mkpath(epic + "/compat/compatdata/5daeb974/pfx"));
        QVERIFY(write(epic + "/cache/prod/catalog-cache.json", R"({"items":{"item5daeb974":{"item":{"title":"Fallout: New Vegas - Ultimate Edition"}}}})"));
        QVERIFY(write(epic + "/installations.jsonl",
                      QByteArray("{\"version\":1,\"entries\":6}\n") + line("A", "5daeb974", games + "/Elsewhere")
                          + line("A", "5daeb974", games + "/FalloutNewVegas", {{"launchExecutable", "Fallout New Vegas English/FalloutNVLauncher.exe"}, {"complete", false}})
                          + line("B", "Other", games + "/Other") + line("C", "Addon", games + "/Addon", {{"parentInstallationId", "B"}})
                          + line("D", "Half", games + "/Half", {{"version", QJsonValue()}}) + line("E", "Gone", games + "/Gone")
                          + line("F", "x';touch y;'", games + "/Half") + "not json\n"));
        DiscoveryPaths paths;
        paths.epicInstallations = epic + "/installations.jsonl";
        const QList<GameEntry> found = GameDiscovery::discoverAll(paths);
        QCOMPARE(found.size(), 2);
        const GameEntry &vegas = found[0];
        QCOMPARE(vegas.title, QString("Fallout: New Vegas - Ultimate Edition"));
        QCOMPARE(vegas.installPath, games + "/FalloutNewVegas/Fallout New Vegas English");
        QCOMPARE(vegas.protonPrefix, epic + "/compat/compatdata/5daeb974/pfx");
        QCOMPARE(vegas.loaderType, QString("CreationEngine"));
        QCOMPARE(vegas.nexusDomain, QString("newvegas"));
        QCOMPARE(vegas.customLaunchCommand,
                 QString("xdg-open 'com.epicgames.launcher://apps/ns5daeb974%3Aitem5daeb974%3A5daeb974?action=launch&silent=true'"));
        QCOMPARE(found[1].title, QString("Other"));
    }

    // Found in the real games: New Vegas goes by the dates of the files, whatever its list says.
    void newVegasLoadsModsInTheOrderOfThePack() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-22380";
        game.appId = "22380";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        const auto dated = [](const QString &path, int year) {
            QFile file(path);
            return file.open(QIODevice::ReadWrite) && file.setFileTime(QDateTime(QDate(year, 1, 1), QTime(0, 0)), QFileDevice::FileModificationTime);
        };
        QVERIFY(write(game.installPath + "/Data/FalloutNV.esm", "master"));
        QVERIFY(write(game.installPath + "/Data/Own.esp", "own"));
        QVERIFY(dated(game.installPath + "/Data/FalloutNV.esm", 2010) && dated(game.installPath + "/Data/Own.esp", 2024));
        const Deployer deployer(dir.filePath("data"));
        int year = 2020;
        for (const QString &name : QStringList{"Alpha.esp", "Bravo.esp", "Base.esm"}) {
            const QString folder = dir.filePath(name.section('.', 0, 0));
            QVERIFY(write(folder + "/" + name, "plugin"));
            QVERIFY(dated(folder + "/" + name, year--)); // The last one is the oldest
            ModEntry hint;
            hint.id = name.section('.', 0, 0).toLower();
            QVERIFY(deployer.installFromPath(game, "Default", folder, hint));
        }
        const auto order = [&] {
            QDir data(game.installPath + "/Data");
            data.setSorting(QDir::Time | QDir::Reversed);
            QFileInfoList files = data.entryInfoList(QDir::Files);
            std::sort(files.begin(), files.end(), [](const QFileInfo &a, const QFileInfo &b) { return a.lastModified() < b.lastModified(); });
            QStringList names;
            for (const QFileInfo &file : std::as_const(files))
                names << file.fileName();
            return names;
        };
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(order(), (QStringList{"FalloutNV.esm", "Own.esp", "Base.esm", "Alpha.esp", "Bravo.esp"}));
        QVERIFY(deployer.moveModPriority(game.id, "Default", "bravo", -1));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(order(), (QStringList{"FalloutNV.esm", "Own.esp", "Base.esm", "Bravo.esp", "Alpha.esp"}));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(order(), (QStringList{"FalloutNV.esm", "Own.esp"}));
    }

    // Found in the real game: it puts a Plugins.txt in the place of plugins.txt, and leaves loose files out until a setting says so.
    void fallout4GetsItsOwnFilesBack() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-377160";
        game.appId = "377160";
        game.title = "Fallout 4";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        const QString user = game.protonPrefix + "/drive_c/users/steamuser", lists = user + "/AppData/Local/Fallout4/";
        const QString ini = user + "/Documents/My Games/Fallout4/Fallout4Custom.ini";
        QVERIFY(write(game.installPath + "/Data/Fallout4.esm", "master"));
        const Deployer deployer(dir.filePath("data"));
        for (const QString &name : QStringList{"alpha", "bravo"}) {
            QVERIFY(write(dir.filePath(name + "/" + name + ".esp"), "plugin"));
            QVERIFY(write(dir.filePath(name + "/Textures/" + name + ".dds"), "texture"));
            ModEntry hint;
            hint.id = name;
            QVERIFY(deployer.installFromPath(game, "Default", dir.filePath(name), hint));
        }
        DeployResult res = deployer.deployProfile(game, "Default");
        QVERIFY(res.ok);
        QCOMPARE(res.notice.count("Start the game once"), 1);
        QVERIFY(!QFileInfo::exists(game.protonPrefix));

        // Nothing there yet: both files are Modbox's, and go again.
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(ini), QByteArray("[Archive]\r\nbInvalidateOlderFiles=1\r\nsResourceDataDirsFinal=\r\n"));
        QCOMPARE(QDir(lists).entryList(QDir::Files), QStringList{"Plugins.txt"});
        QVERIFY(deployer.undeploy(game).ok);
        QVERIFY(!QFileInfo::exists(ini) && QDir(lists).isEmpty());

        // The game's list under another name. A list with the mods turned off in the wrong order gets the pack's.
        QVERIFY(write(lists + "plugins.txt", "# mine\n*Own.esp\nbravo.esp\nalpha.esp\n"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(lists + "plugins.txt"), QByteArray("# mine\n*Own.esp\n*alpha.esp\n*bravo.esp\n"));
        QVERIFY(QFile::rename(lists + "plugins.txt", lists + "Plugins.txt"));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(lists + "Plugins.txt"), QByteArray("# mine\n*Own.esp\nbravo.esp\nalpha.esp\n"));

        // The player's own settings stay, also those changed while the mods were on.
        const QList<QByteArray> inis{"[Display]\r\niSize=1\r\n", "[Display]\niSize=1\n[archive]\nbInvalidateOlderFiles = 0 \nsOther=a\n\n[Last]\nx=1\n",
                                     "\xef\xbb\xbf[Archive]\r\nsResourceDataDirsFinal=STRINGS\\\r\n", "[Archive]\r\n"};
        for (const QByteArray &before : inis) {
            QVERIFY(write(ini, before));
            QVERIFY(deployer.deployProfile(game, "Default").ok);
            const QByteArray during = read(ini);
            QVERIFY2(during.contains("bInvalidateOlderFiles=1") && during.contains("sResourceDataDirsFinal=\r\n") == before.contains('\r'), during);
            QCOMPARE(during.toLower().count("[archive]"), 1);
            QVERIFY(deployer.undeploy(game).ok);
            QCOMPARE(read(ini).replace("bInvalidateOlderFiles = 0\n", "bInvalidateOlderFiles = 0 \n"), before);
        }
        QVERIFY(write(ini, "[Display]\r\niSize=1\r\n"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QVERIFY(write(ini, read(ini).replace("OlderFiles=1", "OlderFiles=0") + "[New]\r\ny=2\r\n"));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(ini), QByteArray("[Display]\r\niSize=1\r\n[Archive]\r\nbInvalidateOlderFiles=0\r\n[New]\r\ny=2\r\n"));
    }

    void theGamesOwnListOfModsStaysAsItWas() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-489830";
        game.appId = "489830";
        game.title = "Skyrim";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.installPath + "/Data/Skyrim.esm", "master"));
        const QString list = game.protonPrefix + "/drive_c/users/steamuser/AppData/Local/Skyrim Special Edition/plugins.txt";
        const Deployer deployer(dir.filePath("data"));
        QString err;
        QVERIFY(write(dir.filePath("mod/Mär’s.esp"), "esp"));
        QVERIFY(write(dir.filePath("mod/SKSE Menu.esp"), "esp"));
        QVERIFY(write(dir.filePath("mod/SKSE/Plugins/menu.dll"), "dll"));
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("mod"), ModEntry{}, nullptr, &err), qPrintable(err));

        // Proton hasn't made the game's folder yet, so there is nowhere to turn the mod on.
        DeployResult res = deployer.deployProfile(game, "Default");
        QVERIFY(res.ok);
        QVERIFY2(res.notice.contains("Start the game once"), qPrintable(res.notice));
        QVERIFY2(res.notice.contains("need SKSE"), qPrintable(res.notice));
        QVERIFY(!QFileInfo::exists(game.protonPrefix));
        QVERIFY(QFileInfo(game.installPath + "/Data/SKSE Menu.esp").isSymLink());

        // Windows text, with letters that aren't UTF-8, and either kind of line end.
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        for (const QByteArray &before : {QByteArray("# mine\r\n*F\xfcr.esp\r\nOff.esp\r\n"), QByteArray("*F\xfcr.esp\nOff.esp\n"), QByteArray()}) {
            QVERIFY(write(list, before));
            res = deployer.deployProfile(game, "Default");
            QVERIFY2(res.ok, qPrintable(res.message));
            const QByteArray end = before.startsWith('*') ? "\n" : "\r\n";
            QCOMPARE(read(list), before + "*M\xe4r\x92s.esp" + end + "*SKSE Menu.esp" + end);
            QVERIFY(deployer.undeploy(game).ok);
            QCOMPARE(read(list), before);
        }

        // Turned off in the game itself, put back by Modbox, then undone: none of it stays behind.
        QVERIFY(write(list, "*Own.esp\r\n"));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QVERIFY(write(list, read(list).replace("*SKSE", "SKSE")));
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QVERIFY(read(list).contains("*SKSE Menu.esp"));
        QVERIFY(write(list, read(list).replace("*SKSE", "SKSE")));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(list), QByteArray("*Own.esp\r\n"));

        // With SKSE there, the notice is about how to start the game.
        QVERIFY(write(dir.filePath("skse/skse64_2_02/skse64_loader.exe"), "exe"));
        QVERIFY(write(dir.filePath("skse/skse64_2_02/src/a.cpp"), "code"));
        QVERIFY(write(dir.filePath("skse/skse64_2_02/Data/Scripts/a.pex"), "script"));
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("skse"), ModEntry{}, nullptr, &err), qPrintable(err));
        res = deployer.deployProfile(game, "Default");
        QVERIFY2(res.notice.contains("starts through skse64_loader.exe"), qPrintable(res.notice));
        QVERIFY(QFileInfo(game.installPath + "/skse64_loader.exe").isSymLink());
        QVERIFY(QFileInfo(game.installPath + "/Data/Scripts/a.pex").isSymLink());
        QVERIFY(!QFileInfo::exists(game.installPath + "/src"));
        QVERIFY(deployer.undeploy(game).ok);

        // A list that can't be read is never replaced.
        QVERIFY(QFile::remove(list));
        QVERIFY(QDir().mkpath(list));
        res = deployer.deployProfile(game, "Default");
        QVERIFY(!res.ok);
        QVERIFY(QFileInfo(list).isDir());
        QVERIFY(!QFileInfo::exists(game.installPath + "/Data/SKSE Menu.esp"));
    }

    // Found in the real Fallout 4 and New Vegas: a patch above the mod it is for does nothing.
    void aPatchLoadsAfterTheModItIsFor() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-377160";
        game.appId = "377160";
        game.title = "Fallout 4";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        const QString list = game.protonPrefix + "/drive_c/users/steamuser/AppData/Local/Fallout4/Plugins.txt";
        const QByteArray own = "apatch.esp\r\n*Own.esp\r\n";
        QVERIFY(write(game.installPath + "/Data/Fallout4.esm", "master"));
        QVERIFY(write(game.installPath + "/Data/Own.esp", "own"));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        QVERIFY(write(list, own));
        const Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &name, const QStringList &masters) {
            ModEntry hint;
            hint.id = name.section('.', 0, 0).toLower();
            return write(dir.filePath("src/" + name + "/" + name), pluginFile(masters)) && deployer.installFromPath(game, "Default", dir.filePath("src/" + name), hint);
        };
        QVERIFY(add("APatch.esp", {"fallout4.esm", "own.esp", "BASE.esp"}) && add("Middle.esp", {"Fallout4.esm"}));
        QVERIFY(add("Base.esp", {"Fallout4.esm", "Mum\u0092s.esp"}) && add(QString::fromUtf8("Mum’s.esp"), {"Fallout4.esm"}));
        QVERIFY(add("Round.esp", {"Trip.esp"}) && add("Trip.esp", {"Round.esp"}));
        const DeployResult res = deployer.deployProfile(game, "Default");
        QVERIFY2(res.ok && res.notice.isEmpty(), qPrintable(res.message + res.notice));
        QCOMPARE(read(list), QByteArray("*Own.esp\r\n*Mum\x92s.esp\r\n*Base.esp\r\n*APatch.esp\r\n*Middle.esp\r\n*Trip.esp\r\n*Round.esp\r\n"));
        QVERIFY(deployer.undeploy(game).ok);
        QCOMPARE(read(list), own);
    }

    void aModInPartsAsksWhichOnes() {
        using Files = QStringList;
        QCOMPARE(modParts({"00 Core/N.esp", "00 Core/meshes/a.nif", "10 Extra/meshes/b.nif", "2 More/Data/x.bsa", "Docs/readme.txt", "fomod/info.xml"}),
                 (Files{"00 Core", "2 More", "10 Extra"}));
        QCOMPARE(modParts({"My Mod/Main/textures/a.dds", "My Mod/HD/textures/a.dds", "My Mod/readme.txt"}), (Files{"My Mod/HD", "My Mod/Main"}));
        QCOMPARE(modParts({"Textures/a.dds", "Optional/textures/a.dds"}), Files());
        QCOMPARE(modParts({"M.esp", "Optional/P.esp"}), Files());
        QCOMPARE(modParts({"Data/M.esp", "Other/Data/P.esp"}), Files());
        QCOMPARE(modParts({"WrapperVersion/d3d11.dll", "InjectorVersion/a.exe"}), Files());
        QCOMPARE(modParts({"a/b/c/textures/x.dds"}), Files());
        QCOMPARE(modParts({}), Files());

        QTemporaryDir dir;
        const QString source = dir.filePath("src"), archive = dir.filePath("Big Mod.zip");
        for (const QString &file : Files{"00 Core/N.esp", "00 Core/Textures/a.dds", "01 HD/textures/A.dds", "01 HD/mcm/x.json", "02 Patch/Data/P.esp", "Docs/manual.txt"})
            QVERIFY(write(source + "/" + file, file.toUtf8()));
        QVERIFY(zip(source, archive));

        // Without a window, the core is what goes in.
        GameEntry game;
        game.id = "steam-377160";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        QVERIFY(write(game.installPath + "/Data/Fallout4.esm", "master"));
        const Deployer deployer(dir.filePath("data"));
        ModEntry mod;
        QString error;
        QVERIFY2(deployer.installFromPath(game, "Default", archive, ModEntry{}, &mod, &error), qPrintable(error));
        QCOMPARE(mod.files, (Files{"Data/N.esp", "Data/Textures/a.dds", "Docs/manual.txt"}));
        QVERIFY(mod.conflicts.isEmpty());

        // In the window, it asks. A later part wins from an earlier one, however it spells the folder.
        AppWindow app;
        QVERIFY(app.addGame("Fallout 4", "CreationEngine"));
        QVERIFY(app.show());
        QVERIFY(app.backend.installLocalMod(archive));
        QVERIFY(app.backend.fomodActive());
        const QVariantMap group = app.backend.fomodState().value("groups").toList().value(0).toMap();
        Files names;
        for (const QVariant &option : group.value("plugins").toList())
            names << option.toMap().value("name").toString() + (option.toMap().value("selected").toBool() ? "*" : "");
        QCOMPARE(names, (Files{"00 Core*", "01 HD", "02 Patch"}));
        app.backend.setFomodOption(0, 1, true);
        app.backend.setFomodOption(0, 2, true);
        app.backend.confirmFomodInstall();
        QVERIFY2(!app.backend.statusError(), qPrintable(app.backend.statusMessage()));
        const ModEntry picked = Deployer(app.dir.filePath("data")).loadState(app.backend.selectedGameId()).findProfile("Default")->mods.value(0);
        QCOMPARE(picked.files, (Files{"Data/N.esp", "Data/P.esp", "Data/Textures/a.dds", "Data/mcm/x.json", "Docs/manual.txt"}));
        QCOMPARE(read(picked.stagingPath + "/Textures/a.dds"), QByteArray("01 HD/textures/A.dds"));

        // One part among other things is the mod itself.
        QVERIFY(write(dir.filePath("one/Fancy Mod 1.2/Q.esp"), "q") && write(dir.filePath("one/How to.pdf"), "pdf"));
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("one"), ModEntry{}, &mod, &error), qPrintable(error));
        QCOMPARE(mod.files, (Files{"Data/Q.esp", "How to.pdf"}));
        QVERIFY(QDir().rename(dir.filePath("one"), dir.filePath("Water 2.1")));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("Water 2.1"), ModEntry{}, &mod, &error));
        QCOMPARE(mod.name, QString("Water"));
        QCOMPARE(mod.version, QString("2.1"));

        // What mods bring for menus and for the settings menu of Fallout 4 goes into Data too.
        QVERIFY(write(dir.filePath("ui/menus/main.xml"), "x") && write(dir.filePath("ui/MCM/Config/a/config.json"), "{}") && write(dir.filePath("ui/shaders/a.sdp"), "s"));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("ui"), ModEntry{}, &mod, &error));
        QCOMPARE(mod.files, (Files{"Data/MCM/Config/a/config.json", "Data/menus/main.xml", "Data/shaders/a.sdp"}));
    }

    void aModThatNeedsAnotherModSaysSo() {
        QTemporaryDir dir;
        GameEntry game;
        game.id = "steam-489830";
        game.appId = "489830";
        game.title = "Skyrim";
        game.loaderType = "CreationEngine";
        game.installPath = dir.filePath("game");
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.installPath + "/Data/Skyrim.esm", "master"));
        QVERIFY(write(game.installPath + "/Data/OwnMod.esp", "own"));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        const Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &name, const QByteArray &contents) {
            write(dir.filePath("src/" + name + "/" + name), contents);
            return deployer.installFromPath(game, "Default", dir.filePath("src/" + name), ModEntry{});
        };
        QVERIFY(add("Patch.esp", pluginFile({"SKYRIM.esm", "ownmod.esp", "Library.esm"})));
        DeployResult res = deployer.deployProfile(game, "Default");
        QVERIFY(res.ok);
        QVERIFY2(res.notice.contains("Patch.esp needs Library.esm"), qPrintable(res.notice));
        QVERIFY2(!res.notice.contains("needs SKYRIM") && !res.notice.contains("needs ownmod"), qPrintable(res.notice));
        QVERIFY(add("library.esm", pluginFile({"Skyrim.esm"})));
        res = deployer.deployProfile(game, "Default");
        QVERIFY2(res.notice.isEmpty(), qPrintable(res.notice));

        // Oblivion's older layout, and files that lie about their sizes.
        const QString file = dir.filePath("x.esp");
        QVERIFY(write(file, pluginFile({"Oblivion.esm"}, 20)));
        QCOMPARE(pluginMasters(file), QStringList{"Oblivion.esm"});
        const QByteArray good = pluginFile({"A.esm", "B.esm"});
        for (qsizetype cut = 0; cut < good.size(); ++cut) {
            QVERIFY(write(file, good.left(cut)));
            QVERIFY(pluginMasters(file).size() <= 2);
            QByteArray wrong = good;
            wrong[cut] = char(0xff);
            QVERIFY(write(file, wrong));
            QVERIFY(pluginMasters(file).size() <= 2);
        }
        QVERIFY(write(file, pluginFile({}) + "XXXX" + QByteArray("\x04\x00\xff\xff\xff\xff", 6)));
        QVERIFY(pluginMasters(file).isEmpty());
    }

    void aModsOwnFolderStaysWhereTheGameNeedsIt() {
        QTemporaryDir dir;
        const auto placed = [&](const QString &loader, const QStringList &files) {
            GameEntry game;
            game.id = "g" + QString::number(QRandomGenerator::global()->generate());
            game.title = "Game";
            game.loaderType = loader;
            game.installPath = dir.filePath(game.id);
            const QString mod = dir.filePath(game.id + "-mod");
            write(game.installPath + "/game.exe", "exe");
            for (const QString &file : files)
                write(mod + "/" + file, "x");
            ModEntry hint, installed;
            hint.id = "Mod";
            Deployer(dir.filePath("data")).installFromPath(game, "Default", mod, hint, &installed);
            return installed.files;
        };
        QCOMPARE(placed("Generic", {"CoolMod/info.json", "CoolMod/textures/b.png"}), QStringList({"CoolMod/info.json", "CoolMod/textures/b.png"}));
        QCOMPARE(placed("CreationEngine", {"CoolMod/Cool.esp", "CoolMod/textures/b.dds"}), QStringList({"Data/Cool.esp", "Data/textures/b.dds"}));
        QCOMPARE(placed("GDWeave", {"A.B/manifest.json", "A.B/A.pck"}), QStringList({"GDWeave/mods/A.B/A.pck", "GDWeave/mods/A.B/manifest.json"}));
        QCOMPARE(placed("GDWeave", {"manifest.json", "A.pck"}), QStringList({"GDWeave/mods/Mod/A.pck", "GDWeave/mods/Mod/manifest.json"}));
    }

    void skyrimIsOnlyReadyOnceItsListIsThere() {
        AppWindow app;
        QVERIFY(write(app.dir.filePath("Skyrim/SkyrimSE.exe"), peHeader(0x8664)));
        QVERIFY(write(app.dir.filePath("Skyrim/Data/Skyrim.esm"), "master"));
        QVERIFY(app.addGame("Skyrim", "CreationEngine", ""));
        QVERIFY(app.addMod("Cool", {"Cool.esp"}));
        QVERIFY(app.backend.setupStep() != "ready");
        QVERIFY2(!app.backend.statusMessage().contains("ready to play"), qPrintable(app.backend.statusMessage()));
    }

    void conflictInspectorShowsFilesAndResolvesWinner() {
        AppWindow app;
        QVERIFY(app.addGame("OverlapGame", "Generic"));
        const QString modA = app.dir.filePath("Alpha");
        const QString modB = app.dir.filePath("Bravo");
        QVERIFY(write(modA + "/shared.txt", "from-alpha"));
        QVERIFY(write(modA + "/only-a.txt", "a"));
        QVERIFY(write(modB + "/shared.txt", "from-bravo"));
        QVERIFY(write(modB + "/only-b.txt", "b"));
        QVERIFY(app.backend.installLocalMod(modA));
        QVERIFY(app.backend.installLocalMod(modB));
        QVERIFY(app.show());

        const QString gameDir = app.dir.filePath("OverlapGame");
        QCOMPARE(read(gameDir + "/shared.txt"), QByteArray("from-bravo"));

        const QVariantMap beforeA = app.backend.inspectModConflicts("Alpha");
        QCOMPARE(beforeA.value("items").toList().size(), 1);
        QCOMPARE(beforeA.value("items").toList().first().toMap().value("isWinner").toBool(), false);
        QCOMPARE(beforeA.value("items").toList().first().toMap().value("winnerId").toString(), QString("Bravo"));

        // Open the conflict inspector dialog in QML and resolve in Alpha's favor.
        QObject *dialog = app.dialog("conflictDialog");
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, QString("Alpha"))));
        QTRY_VERIFY(dialog->property("opened").toBool());

        QVERIFY(app.backend.resolveConflictWinner("Alpha", "Bravo"));
        QCOMPARE(read(gameDir + "/shared.txt"), QByteArray("from-alpha"));

        const QVariantMap afterA = app.backend.inspectModConflicts("Alpha");
        QCOMPARE(afterA.value("items").toList().first().toMap().value("isWinner").toBool(), true);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("opened").toBool());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void configEditorPreservesSymlinksCrLfAndDiscoversNewLoaders() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("Game");
        const QString stagingDir = dir.filePath("staging/mod1");
        const QString otherDriveCfg = dir.filePath("other-drive/External.cfg");
        // Mix of CRLF and LF lines + Windows-1252 accented bytes (J\xfcrgen) to verify byte-exact preservation.
        QVERIFY(write(stagingDir + "/BepInEx/config/Hero.cfg", QByteArray("[Main]\r\nAuthor = J\xfcrgen\nEnabled = true\r\n")));
        QVERIFY(write(stagingDir + "/BepInEx/config/Bom.cfg", QByteArray("\xEF\xBB\xBF[Main]\nKey = old\n")));
        QVERIFY(write(gameDir + "/UserData/MelonPreferences.cfg", "[Melon]\nDebug = false\n"));
        QVERIFY(write(gameDir + "/Data/SKSE/Plugins/SkyUI.ini", "[UI]\nScale = 1.0\n"));
        QVERIFY(write(otherDriveCfg, "[Drive]\nKey = value\n"));
        QVERIFY(QDir().mkpath(gameDir + "/BepInEx/config"));
        QVERIFY(QFile::link(stagingDir + "/BepInEx/config/Hero.cfg", gameDir + "/BepInEx/config/Hero.cfg"));
        // Users who symlink a config onto another drive still see it.
        QVERIFY(QFile::link(otherDriveCfg, gameDir + "/BepInEx/config/External.cfg"));

        GameEntry game;
        game.id = "custom-game";
        game.installPath = gameDir;
        ModEntry mod;
        mod.id = "mod1";
        mod.enabled = true;
        mod.stagingPath = stagingDir;
        ProfileEntry prof;
        prof.name = "Default";
        prof.mods = {mod};

        const QStringList found = ConfigEditor::discoverConfigFiles(game, prof);
        QVERIFY(std::any_of(found.cbegin(), found.cend(), [](const QString &p) { return p.endsWith("Hero.cfg"); }));
        QVERIFY(std::any_of(found.cbegin(), found.cend(), [](const QString &p) { return p.endsWith("MelonPreferences.cfg"); }));
        QVERIFY(std::any_of(found.cbegin(), found.cend(), [](const QString &p) { return p.endsWith("SkyUI.ini"); }));
        QVERIFY(std::any_of(found.cbegin(), found.cend(), [](const QString &p) { return p.endsWith("External.cfg"); }));

        // Updating preserves symlink, Windows-1252 bytes, per-line CRLF/LF endings, and strips newlines from value.
        QString err;
        QVERIFY2(ConfigEditor::updateConfigValue(gameDir + "/BepInEx/config/Hero.cfg", "Main", "Enabled", "false\nInjected = 1", &err), qPrintable(err));
        QVERIFY(QFileInfo(gameDir + "/BepInEx/config/Hero.cfg").isSymLink());
        const QByteArray updated = read(stagingDir + "/BepInEx/config/Hero.cfg");
        QCOMPARE(updated, QByteArray("[Main]\r\nAuthor = J\xfcrgen\nEnabled = falseInjected = 1\r\n"));

        // UTF-8 BOM survives editing too.
        QVERIFY2(ConfigEditor::updateConfigValue(stagingDir + "/BepInEx/config/Bom.cfg", "Main", "Key", "new", &err), qPrintable(err));
        QCOMPARE(read(stagingDir + "/BepInEx/config/Bom.cfg"), QByteArray("\xEF\xBB\xBF[Main]\nKey = new\n"));
    }

    void logReaderFindsLogsSafelyAndBoundsHugeFiles() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("Game");
        const QString prefix = dir.filePath("pfx");
        const QString outside = dir.filePath("secret.log");
        QVERIFY(write(outside, "TOP SECRET\n"));
        QVERIFY(QDir().mkpath(gameDir + "/BepInEx"));
        // Malicious symlink pointing outside the game folder must be ignored.
        QVERIFY(QFile::link(outside, gameDir + "/BepInEx/LogOutput.log"));

        // Huge MelonLoader log with ANSI escape codes (> 64 KB), newer than SKSE log.
        QByteArray huge;
        for (int i = 0; i < 4000; ++i)
            huge += "\x1b[32mLine " + QByteArray::number(i) + " padding-padding-padding-padding\x1b[0m\n";
        const QString skseLog = prefix + "/drive_c/users/steamuser/Documents/My Games/Skyrim Special Edition/SKSE/skse64.log";
        QVERIFY(write(skseLog, "SKSE64 runtime\n"));
        {
            QFile older(skseLog);
            QVERIFY(older.open(QIODevice::ReadWrite));
            older.setFileTime(QDateTime::currentDateTime().addDays(-2), QFileDevice::FileModificationTime);
        }
        QVERIFY(write(gameDir + "/MelonLoader/Latest.log", huge));

        GameEntry game;
        game.id = "custom-game";
        game.installPath = gameDir;
        game.protonPrefix = prefix;

        const QList<LoaderLogEntry> logs = LogReader::discoverLogs(game);
        QVERIFY(std::none_of(logs.cbegin(), logs.cend(), [](const LoaderLogEntry &e) { return e.label == "BepInEx"; }));
        QVERIFY(logs.size() >= 2);
        // Newest log comes first!
        QCOMPARE(logs.first().label, QString("MelonLoader"));
        QVERIFY(std::any_of(logs.cbegin(), logs.cend(), [](const LoaderLogEntry &e) { return e.label == "SKSE"; }));

        const LoaderLogSnippet snip = LogReader::readTail(logs.first(), 10);
        QVERIFY(snip.ok);
        QVERIFY(snip.truncated);
        QCOMPARE(snip.text.split('\n').size(), 10);
        QVERIFY(!snip.text.contains("\x1b["));
        QVERIFY(snip.text.endsWith("Line 3999 padding-padding-padding-padding"));

        // Home path redaction removes both Linux and Wine paths.
        QCOMPARE(LogReader::redactHome("/home/alice/Games/foo and Z:\\home\\alice\\bar", "/home/alice"),
                 QString("~/Games/foo and Z:~\\bar"));
    }

    void cliModsConflictsToggleRemoveLogAndDoctor() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("Game");
        const QString prefix = dir.filePath("pfx");
        const QString dataDir = dir.filePath("data");
        QVERIFY(write(gameDir + "/game.exe", peHeader(0x8664)));
        QVERIFY(write(gameDir + "/BepInEx/LogOutput.log", "Loaded mod OK\n"));
        QVERIFY(write(prefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        const QString modA = dir.filePath("Alpha");
        const QString modB = dir.filePath("Bravo");
        QVERIFY(write(modA + "/plugins/shared.dll", "a"));
        QVERIFY(write(modB + "/plugins/shared.dll", "b"));

        DiscoveryPaths paths;
        paths.customGamesJson = dataDir + "/custom-games.json";
        GameEntry game;
        game.id = "custom-cli";
        game.title = "CliGame";
        game.installPath = gameDir;
        game.protonPrefix = prefix;
        game.isProton = true;
        game.loaderType = "BepInEx";
        game.isCustom = true;
        QString err;
        QVERIFY(Backend::saveCustomGame(paths, Deployer(dataDir), &game, &err));

        auto runCli = [&](const QStringList &args) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("XDG_DATA_HOME", dir.filePath("xdg"));
            p.setProcessEnvironment(env);
            QStringList full = args;
            full << "--data-dir" << dataDir;
            p.start(QStringLiteral(MODBOX_BINARY), full);
            p.waitForFinished(15000);
            return std::make_pair(p.exitCode(), p.readAllStandardOutput());
        };
        // Save custom game into XDG path where Cli::run looks by default too.
        DiscoveryPaths xdgPaths;
        xdgPaths.customGamesJson = dir.filePath("xdg/modbox/custom-games.json");
        QVERIFY(GameDiscovery::saveCustomGames(xdgPaths.customGamesJson, {game}));

        QCOMPARE(runCli({"install", "CliGame", modA}).first, 0);
        QCOMPARE(runCli({"install", "CliGame", modB}).first, 0);
        QCOMPARE(runCli({"deploy", "CliGame", "--auto-proton"}).first, 0);

        auto [modsCode, modsOut] = runCli({"mods", "CliGame", "--json"});
        QCOMPARE(modsCode, 0);
        QCOMPARE(QJsonDocument::fromJson(modsOut).object().value("mods").toArray().size(), 2);

        auto [confCode, confOut] = runCli({"conflicts", "CliGame", "--json"});
        QCOMPARE(confCode, 0);
        const QJsonObject confObj = QJsonDocument::fromJson(confOut).object();
        QCOMPARE(confObj.value("conflictCount").toInt(), 1);
        QCOMPARE(confObj.value("items").toArray().first().toObject().value("winnerId").toString(), QString("Bravo"));

        auto [logCode, logOut] = runCli({"log", "CliGame", "--json"});
        QCOMPARE(logCode, 0);
        QVERIFY(QJsonDocument::fromJson(logOut).object().value("text").toString().contains("Loaded mod OK"));

        auto [docOkCode, docOkOut] = runCli({"doctor", "CliGame", "--json"});
        QCOMPARE(docOkCode, 0);
        QCOMPARE(QJsonDocument::fromJson(docOkOut).object().value("ok").toBool(), true);

        // Partial names and mistyped flags are refused by toggle/remove!
        QCOMPARE(runCli({"remove", "CliGame", "Bra"}).first, 1);
        QCOMPARE(runCli({"toggle", "CliGame", "Bravo", "--of"}).first, 1);
        // Without --deploy, toggle reminds the user to run modbox deploy.
        auto [togNoDepCode, togNoDepOut] = runCli({"toggle", "CliGame", "Bravo", "--off"});
        QCOMPARE(togNoDepCode, 0);
        QVERIFY(QString::fromUtf8(togNoDepOut).contains("modbox deploy"));
        QCOMPARE(runCli({"toggle", "CliGame", "Bravo", "--on", "--deploy", "--auto-proton", "--json"}).first, 0);

        QCOMPARE(runCli({"toggle", "CliGame", "Bravo", "--off", "--deploy", "--auto-proton", "--json"}).first, 0);
        QCOMPARE(read(gameDir + "/BepInEx/plugins/shared.dll"), QByteArray("a"));

        QCOMPARE(runCli({"remove", "CliGame", "Bravo", "--deploy", "--auto-proton", "--json"}).first, 0);
        auto [modsAfterCode, modsAfterOut] = runCli({"mods", "CliGame", "--json"});
        QCOMPARE(modsAfterCode, 0);
        QCOMPARE(QJsonDocument::fromJson(modsAfterOut).object().value("mods").toArray().size(), 1);

        // Break Alpha's staging folder and confirm `doctor` catches both missing staging and broken link!
        const GameModState st = Deployer(dataDir).loadState(game.id);
        QVERIFY(QDir(st.findProfile("Default")->mods.first().stagingPath).removeRecursively());
        auto [docBadCode, docBadOut] = runCli({"doctor", "CliGame", "--json"});
        QCOMPARE(docBadCode, 1);
        QVERIFY(QJsonDocument::fromJson(docBadOut).object().value("issueCount").toInt() >= 2);

        // Skyrim without a Proton prefix yet: doctor warns that plugins aren't turned on yet!
        const QString skyDir = dir.filePath("SkyNoPfx");
        QVERIFY(write(skyDir + "/SkyrimSE.exe", peHeader(0x8664)));
        QVERIFY(write(skyDir + "/Data/Skyrim.esm", "master"));
        const QString skyMod = dir.filePath("SkyMod");
        QVERIFY(write(skyMod + "/Quest.esp", "esp"));
        GameEntry sky;
        sky.id = "custom-skynopfx";
        sky.title = "SkyNoPfx";
        sky.installPath = skyDir;
        sky.loaderType = "CreationEngine";
        sky.isCustom = true;
        QVERIFY(GameDiscovery::saveCustomGames(xdgPaths.customGamesJson, {game, sky}));
        QCOMPARE(runCli({"install", "SkyNoPfx", skyMod}).first, 0);
        QCOMPARE(runCli({"deploy", "SkyNoPfx"}).first, 0);
        auto [skyDocCode, skyDocOut] = runCli({"doctor", "SkyNoPfx", "--json"});
        QCOMPARE(skyDocCode, 1);
        QVERIFY(QString::fromUtf8(skyDocOut).contains("aren't turned on"));
    }

    void logDialogAndModDetailNexusPickerWork() {
        AppWindow app;
        QVERIFY(app.addGame("LogAndNexus", "BepInEx"));
        const QString gameDir = app.dir.filePath("LogAndNexus");
        app.backend.selectGameById("custom-logandnexus");
        QVERIFY(app.show());

        // Before any log exists on disk, the log dialog still opens with a clear empty message and Copy disabled.
        QObject *logDialog = app.dialog("logDialog");
        QVERIFY(logDialog);
        QVERIFY(QMetaObject::invokeMethod(logDialog, "openLog"));
        QTRY_VERIFY(logDialog->property("opened").toBool());
        QObject *logText = app.find("logDialogText");
        QObject *logCopy = app.find("logCopyButton");
        QVERIFY(logText);
        QVERIFY(logCopy);
        QVERIFY(logText->property("text").toString().contains("Start the game once with mods"));
        QVERIFY(!logCopy->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(logDialog, "close"));
        QTRY_VERIFY(!logDialog->property("opened").toBool());

        // Now a log appears on disk WITHOUT triggering profileStateChanged: opening the dialog finds it and scrolls to the end!
        QByteArray longLog;
        for (int i = 1; i <= 120; ++i)
            longLog += "Line " + QByteArray::number(i) + ": loader progress\n";
        longLog += "FINAL_MARKER_AT_BOTTOM\n";
        QVERIFY(write(gameDir + "/BepInEx/LogOutput.log", longLog));
        QVERIFY(QMetaObject::invokeMethod(logDialog, "openLog"));
        QTRY_VERIFY(logDialog->property("opened").toBool());
        QVERIFY(logText->property("text").toString().contains("FINAL_MARKER_AT_BOTTOM"));
        QVERIFY(logCopy->property("enabled").toBool());
        QObject *logScroll = app.find("logDialogScroll");
        QVERIFY(logScroll);
        QTRY_VERIFY(logScroll->property("contentItem").value<QObject *>()->property("contentY").toReal() > 0.0);
        QVERIFY(QMetaObject::invokeMethod(logDialog, "close"));
        QTRY_VERIFY(!logDialog->property("opened").toBool());

        // Mock Nexus API serving files.json (Main + Optional + Archived), download_link.json, and zip payload.
        const QString zipSrc = app.dir.filePath("opt-src");
        QVERIFY(write(zipSrc + "/optional-patch.txt", "opt-content"));
        const QString zipPath = app.dir.filePath("optional.zip");
        QCOMPARE(QProcess::execute("bsdtar", {"-a", "-cf", zipPath, "-C", zipSrc, "."}), 0);
        const QByteArray zipBytes = read(zipPath);

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString baseUrl = "http://127.0.0.1:" + QString::number(server.serverPort());
        bool multiMain = false;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&, socket, baseUrl, zipBytes] {
                const QByteArray req = socket->readAll();
                const QByteArray firstLine = req.left(req.indexOf("\r\n"));
                QByteArray body;
                if (firstLine.contains("/files.json")) {
                    body = multiMain
                               ? "{\"files\":["
                                 "{\"file_id\":101,\"name\":\"For 1.5.97\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"is_primary\":true,\"size_kb\":500,\"uploaded_timestamp\":100},"
                                 "{\"file_id\":102,\"name\":\"For 1.6.1170\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"is_primary\":false,\"size_kb\":510,\"uploaded_timestamp\":200}"
                                 "]}"
                               : "{\"files\":["
                                 "{\"file_id\":101,\"name\":\"Main File\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"is_primary\":true,\"size_kb\":500,\"uploaded_timestamp\":100},"
                                 "{\"file_id\":202,\"name\":\"Optional Patch\",\"version\":\"1.1\",\"category_name\":\"OPTIONAL\",\"is_primary\":false,\"size_kb\":120,\"uploaded_timestamp\":200},"
                                 "{\"file_id\":303,\"name\":\"Old Build\",\"version\":\"0.9\",\"category_name\":\"ARCHIVED\",\"is_primary\":false,\"size_kb\":400,\"uploaded_timestamp\":50}"
                                 "]}";
                } else if (firstLine.contains("/files/101/download_link.json")) {
                    body = "[{\"URI\":\"" + baseUrl.toUtf8() + "/dl/main.zip\"}]";
                } else if (firstLine.contains("/files/202/download_link.json")) {
                    body = "[{\"URI\":\"" + baseUrl.toUtf8() + "/dl/optional.zip\"}]";
                } else if (firstLine.contains("/dl/main.zip") || firstLine.contains("/dl/optional.zip")) {
                    body = zipBytes;
                }
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        app.backend.setNexusUrl(baseUrl);
        app.backend.setNexusApiKey("test-key");

        QObject *detailDialog = app.dialog("modDetailDialog");
        QVERIFY(detailDialog);
        const QVariantMap pkg{
            {"fullName", "nexus-demo-42"},
            {"name", "Demo Mod"},
            {"owner", "Author"},
            {"latestVersion", "1.0"},
            {"description", "Full detailed description."},
            {"source", "nexus"},
            {"packageUrl", "https://www.nexusmods.com/demo/mods/42"},
        };
        QVERIFY(QMetaObject::invokeMethod(detailDialog, "openFor", Q_ARG(QVariant, pkg), Q_ARG(QVariant, false)));
        QTRY_VERIFY(detailDialog->property("opened").toBool());
        QTRY_COMPARE(app.backend.nexusModFiles().size(), 2); // Archived file filtered out!
        QCOMPARE(app.backend.nexusModFiles().at(0).toMap().value("fileId").toString(), QString("101"));
        QCOMPARE(app.backend.nexusModFiles().at(1).toMap().value("fileId").toString(), QString("202"));

        // Generic file name ("Main File") keeps the mod's own name ("Demo Mod").
        app.backend.installNexusModFile("https://www.nexusmods.com/demo/mods/42", "Demo Mod", "101", "Main File");
        QTRY_VERIFY(!app.backend.busy());
        QCOMPARE(app.backend.mods().size(), 1);
        QCOMPARE(app.backend.mods().at(0).toMap().value("name").toString(), QString("Demo Mod"));

        // Specific file name ("Optional Patch") appends in parentheses: "Demo Mod (Optional Patch)".
        app.backend.installNexusModFile("https://www.nexusmods.com/demo/mods/42", "Demo Mod", "202", "Optional Patch");
        QTRY_VERIFY(!app.backend.busy());
        QCOMPARE(read(gameDir + "/BepInEx/plugins/nexus-demo-42-202/optional-patch.txt"), QByteArray("opt-content"));
        QStringList installedNames;
        for (const QVariant &v : app.backend.mods())
            installedNames << v.toMap().value("name").toString();
        QVERIFY(installedNames.contains("Demo Mod"));
        QVERIFY(installedNames.contains("Demo Mod (Optional Patch)"));
        QCOMPARE(Backend::nexusDisplayName("Cool Mod", "1080p"), QString("Cool Mod (1080p)"));
        QCOMPARE(Backend::nexusDisplayName("Cool Mod", "Cool Mod v1.2.3"), QString("Cool Mod"));

        QVERIFY(QMetaObject::invokeMethod(detailDialog, "close"));
        QTRY_VERIFY(!detailDialog->property("opened").toBool());

        // When a Nexus mod has multiple MAIN files, clicking Add automatically opens the file picker instead of guessing!
        multiMain = true;
        app.backend.installNexusMod("https://www.nexusmods.com/demo/mods/42", "nexus-demo-42", "Demo Mod");
        QTRY_VERIFY(detailDialog->property("opened").toBool());
        QCOMPARE(app.backend.nexusModFiles().size(), 2);
        QVERIFY(QMetaObject::invokeMethod(detailDialog, "close"));
        QTRY_VERIFY(!detailDialog->property("opened").toBool());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void anUpdateCheckOnlySaysWhatItKnows() {
        QTemporaryDir dir;
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        for (const char *name : {"one", "two"})
            QVERIFY(write(dir.filePath(QString(name) + "/SkyrimSE.exe"), "EXE"));
        QVERIFY(write(dir.filePath("src/Data/Nice.esp"), "ESP"));

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [socket] {
                socket->readAll();
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: 12\r\nConnection: close\r\n\r\n<html>Sorry!");
                socket->disconnectFromHost();
            });
        });

        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Two", dir.filePath("two"), "CreationEngine", "", "skyrimspecialedition", ""));
        const QString other = backend.selectedGameId();
        QVERIFY(backend.addCustomGame("One", dir.filePath("one"), "CreationEngine", "", "skyrimspecialedition", ""));
        GameEntry game;
        game.id = backend.selectedGameId();
        game.installPath = dir.filePath("one");
        game.loaderType = "CreationEngine";
        ModEntry hint;
        hint.id = "nexus-skyrimspecialedition-1-101";
        hint.name = "Nice Mod";
        hint.version = "1.0";
        QVERIFY(Deployer(dir.filePath("data")).installFromPath(game, "Default", dir.filePath("src"), hint));
        backend.rescanGames();
        backend.selectGameById(game.id);
        backend.setNexusUrl("http://127.0.0.1:" + QString::number(server.serverPort()));
        backend.setNexusApiKey("key");

        // A page that isn't the list of files says nothing about updates.
        backend.checkModUpdates();
        QTRY_VERIFY(backend.statusError());
        QVERIFY2(backend.statusMessage().contains("Nexus"), qPrintable(backend.statusMessage()));

        // Nor does an answer about one game say anything about the next one.
        backend.checkModUpdates();
        QCOMPARE(backend.statusMessage(), QString("Looking for updates..."));
        backend.selectGameById(other);
        QTest::qWait(300);
        QVERIFY2(!backend.statusError() && !backend.statusMessage().contains("up to date"), qPrintable(backend.statusMessage()));
        QVERIFY2(!backend.statusMessage().contains("Looking"), qPrintable(backend.statusMessage()));
    }

    void nexusUpdateCheckFollowsFileUpdatesStrictly() {
        QTemporaryDir dir;
        const QString gameDir = dir.filePath("skyrim");
        QVERIFY(QDir().mkpath(gameDir + "/Data"));
        QVERIFY(write(gameDir + "/SkyrimSE.exe", "EXE"));

        const QString updZipSrc = dir.filePath("upd-src");
        QVERIFY(write(updZipSrc + "/Data/SkyUI.esp", "ESP_V2"));
        const QString updZipPath = dir.filePath("skyui-v2.zip");
        QCOMPARE(QProcess::execute("bsdtar", {"-a", "-cf", updZipPath, "-C", updZipSrc, "."}), 0);
        const QByteArray updZipBytes = read(updZipPath);

        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        const QString dataDir = dir.filePath("data");

        Backend backend(paths, dataDir, true);
        QVERIFY(backend.addCustomGame("Skyrim SE", gameDir, "CreationEngine", "", "skyrimspecialedition", ""));
        const QString gameId = backend.selectedGameId();
        GameEntry game;
        game.id = gameId;
        game.title = "Skyrim SE";
        game.installPath = gameDir;
        game.loaderType = "CreationEngine";
        game.nexusDomain = "skyrimspecialedition";

        Deployer deployer(dataDir);
        const auto addNexus = [&](const QString &id, const QString &name, const QString &ver, const QString &esp) {
            const QString src = dir.filePath("src-" + id);
            QVERIFY(write(src + "/Data/" + esp, "ESP_V1"));
            ModEntry hint;
            hint.id = id;
            hint.name = name;
            hint.version = ver;
            hint.source = "nexus";
            QVERIFY(deployer.installFromPath(game, "Default", src, hint));
        };
        // 1) Mod 12604 file 101 -> replaced via file_updates by 102 (v2.0) -> MUST offer update.
        addNexus("nexus-skyrimspecialedition-12604-101", "SkyUI", "1.0", "SkyUI.esp");
        // 2) Mod 500 file 201 (For 1.5.97 v1.0) alongside unrelated MAIN 202 (For 1.6.1170 v2.0) -> MUST NOT offer update.
        addNexus("nexus-skyrimspecialedition-500-201", "MultiMain (For 1.5.97)", "1.0", "Multi.esp");
        // 3) Mod 600 file 301 (Optional Patch v1.0) alongside MAIN 302 (v3.0) with no file_updates link -> MUST NOT offer update.
        addNexus("nexus-skyrimspecialedition-600-301", "OptMod (Optional Patch)", "1.0", "Opt.esp");
        // 4) Mod 700 file 401 with cyclic file_updates 401 -> 402 -> 401 -> must terminate cleanly without hanging.
        addNexus("nexus-skyrimspecialedition-700-401", "CycleMod", "1.0", "Cycle.esp");

        backend.rescanGames();
        backend.selectGameById(gameId);

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString baseUrl = "http://127.0.0.1:" + QString::number(server.serverPort());
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&, socket, baseUrl, updZipBytes] {
                const QByteArray req = socket->readAll();
                const QByteArray firstLine = req.left(req.indexOf("\r\n"));
                QByteArray body;
                if (firstLine.contains("/mods/12604/files.json")) {
                    body = "{\"files\":["
                           "{\"file_id\":101,\"name\":\"SkyUI\",\"version\":\"1.0\",\"category_name\":\"OLD_VERSION\",\"uploaded_timestamp\":100},"
                           "{\"file_id\":102,\"name\":\"SkyUI\",\"version\":\"2.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":200}"
                           "],\"file_updates\":[{\"old_file_id\":101,\"new_file_id\":102}]}";
                } else if (firstLine.contains("/mods/500/files.json")) {
                    body = "{\"files\":["
                           "{\"file_id\":201,\"name\":\"For 1.5.97\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":100},"
                           "{\"file_id\":202,\"name\":\"For 1.6.1170\",\"version\":\"2.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":200}"
                           "],\"file_updates\":[]}";
                } else if (firstLine.contains("/mods/600/files.json")) {
                    body = "{\"files\":["
                           "{\"file_id\":301,\"name\":\"Optional Patch\",\"version\":\"1.0\",\"category_name\":\"OPTIONAL\",\"uploaded_timestamp\":100},"
                           "{\"file_id\":302,\"name\":\"Main File\",\"version\":\"3.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":200}"
                           "],\"file_updates\":[]}";
                } else if (firstLine.contains("/mods/700/files.json")) {
                    body = "{\"files\":["
                           "{\"file_id\":401,\"name\":\"Cycle\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":100},"
                           "{\"file_id\":402,\"name\":\"Cycle\",\"version\":\"1.0\",\"category_name\":\"MAIN\",\"uploaded_timestamp\":100}"
                           "],\"file_updates\":[{\"old_file_id\":401,\"new_file_id\":402},{\"old_file_id\":402,\"new_file_id\":401}]}";
                } else if (firstLine.contains("/mods/12604/files/102/download_link.json")) {
                    body = "[{\"URI\":\"" + baseUrl.toUtf8() + "/dl/skyui-v2.zip\"}]";
                } else if (firstLine.contains("/dl/skyui-v2.zip")) {
                    body = updZipBytes;
                }
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });

        backend.setNexusUrl(baseUrl);
        QVERIFY(backend.canCheckUpdates());
        // Without API key, tells user cleanly.
        backend.checkModUpdates();
        QVERIFY(backend.statusMessage().contains("Nexus Mods key"));

        // With API key, only SkyUI (verified via file_updates) shows an update!
        backend.setNexusApiKey("test-key");
        backend.checkModUpdates();
        QTRY_COMPARE(backend.outdatedModCount(), 1);
        QVariantMap skyui, multi, opt;
        for (const QVariant &v : backend.mods()) {
            const QVariantMap m = v.toMap();
            if (m.value("name").toString() == "SkyUI") skyui = m;
            if (m.value("name").toString().startsWith("MultiMain")) multi = m;
            if (m.value("name").toString().startsWith("OptMod")) opt = m;
        }
        QVERIFY(skyui.value("updateAvailable").toBool());
        QCOMPARE(skyui.value("latestVersion").toString(), QString("2.0"));
        QVERIFY(!multi.value("updateAvailable").toBool());
        QVERIFY(!opt.value("updateAvailable").toBool());

        // Clicking Update installs file 102 IN PLACE, keeping SkyUI's name & slot, and clears outdatedModCount to 0!
        backend.updateMod("nexus-skyrimspecialedition-12604-101");
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.outdatedModCount(), 0);
        QCOMPARE(backend.mods().size(), 4);
        QCOMPARE(read(gameDir + "/Data/SkyUI.esp"), QByteArray("ESP_V2"));

        // Re-checking updates after updating must still show 0 outdated mods!
        backend.checkModUpdates();
        QTRY_VERIFY(backend.statusMessage().contains("up to date"));
        QCOMPARE(backend.outdatedModCount(), 0);
    }

    void disabledDependencyHintAndEnterConflictShortcutWork() {
        AppWindow app;
        QVERIFY(app.addGame("DepShortcut", "Generic"));
        const QString gameDir = app.dir.filePath("DepShortcut");
        const QString gameId = app.backend.selectedGameId();
        GameEntry game;
        game.id = gameId;
        game.title = "DepShortcut";
        game.installPath = gameDir;
        game.loaderType = "Generic";

        Deployer deployer(app.dir.filePath("data"));
        const QString baseSrc = app.dir.filePath("base-src");
        QVERIFY(write(baseSrc + "/base.txt", "base"));
        ModEntry baseHint;
        baseHint.id = "Author-BaseLib";
        baseHint.name = "BaseLib";
        baseHint.version = "1.0.0";
        QVERIFY(deployer.installFromPath(game, "Default", baseSrc, baseHint));

        const QString depSrc = app.dir.filePath("dep-src");
        QVERIFY(write(depSrc + "/dep.txt", "dep"));
        ModEntry depHint;
        depHint.id = "Author-DepLib";
        depHint.name = "DepLib";
        depHint.version = "1.0.0";
        depHint.dependencies = {"Author-BaseLib-1.0.0"};
        QVERIFY(deployer.installFromPath(game, "Default", depSrc, depHint));

        const QString mainSrc = app.dir.filePath("main-src");
        QVERIFY(write(mainSrc + "/shared.txt", "from-main"));
        ModEntry mainHint;
        mainHint.id = "Author-MainMod";
        mainHint.name = "MainMod";
        mainHint.version = "1.0.0";
        mainHint.dependencies = {"Author-DepLib-1.0.0"};
        QVERIFY(deployer.installFromPath(game, "Default", mainSrc, mainHint));

        const QString clashSrc = app.dir.filePath("clash-src");
        QVERIFY(write(clashSrc + "/shared.txt", "from-clash"));
        ModEntry clashHint;
        clashHint.id = "Author-ClashMod";
        clashHint.name = "ClashMod";
        clashHint.version = "1.0.0";
        QVERIFY(deployer.installFromPath(game, "Default", clashSrc, clashHint));

        // Turn off both BaseLib and DepLib so MainMod has a disabled dependency chain.
        QVERIFY(deployer.setModEnabled(gameId, "Default", "Author-BaseLib", false));
        QVERIFY(deployer.setModEnabled(gameId, "Default", "Author-DepLib", false));
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);

        app.backend.rescanGames();
        app.backend.selectGameById(gameId);
        QVERIFY(app.show());

        // Backend reports MainMod's disabled dependency cleanly.
        QVariantMap mainRow;
        for (const QVariant &v : app.backend.mods()) {
            const QVariantMap m = v.toMap();
            if (m.value("id").toString() == "Author-MainMod")
                mainRow = m;
        }
        QCOMPARE(mainRow.value("disabledDepIds").toStringList(), QStringList{"Author-DepLib"});
        QCOMPARE(mainRow.value("disabledDepSummary").toString(), QString("DepLib"));

        // `modbox doctor` also reports the turned-off dependency.
        {
            const QString xdg = app.dir.filePath("xdg-doc");
            const QString dataDir = app.dir.filePath("data");
            DiscoveryPaths cliPaths;
            cliPaths.customGamesJson = xdg + "/modbox/custom-games.json";
            GameEntry customGame = game;
            customGame.isCustom = true;
            QVERIFY(GameDiscovery::saveCustomGames(cliPaths.customGamesJson, {customGame}));
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("XDG_DATA_HOME", xdg);
            p.setProcessEnvironment(env);
            p.start(QCoreApplication::applicationDirPath() + "/modbox", {"doctor", "DepShortcut", "--data-dir", dataDir});
            QVERIFY(p.waitForFinished(10000));
            const QByteArray docOut = p.readAllStandardOutput() + p.readAllStandardError();
            QCOMPARE(p.exitCode(), 1);
            QVERIFY2(QString::fromUtf8(docOut).contains("MainMod needs DepLib, which is turned off."), docOut.constData());
        }

        // Clicking Turn on enables DepLib AND transitively enables BaseLib, clearing the warning!
        app.backend.enableMods({"Author-DepLib"});
        for (const QVariant &v : app.backend.mods()) {
            const QVariantMap m = v.toMap();
            QVERIFY(m.value("enabled").toBool());
            QVERIFY(m.value("disabledDepIds").toStringList().isEmpty());
        }
        QVERIFY(QFileInfo::exists(gameDir + "/base.txt"));
        QVERIFY(QFileInfo::exists(gameDir + "/dep.txt"));

        // Pressing Enter on a conflicting mod in modList opens ConflictDialog; on a non-conflicting mod it does not.
        QQuickItem *modList = qobject_cast<QQuickItem *>(app.find("modList"));
        QObject *conflictDialog = app.dialog("conflictDialog");
        QVERIFY(modList);
        QVERIFY(conflictDialog);
        int nonClashIdx = -1, clashIdx = -1;
        const QVariantList shownMods = modList->property("mods").toList();
        for (int i = 0; i < shownMods.size(); ++i) {
            const QVariantMap m = shownMods[i].toMap();
            if (m.value("id").toString() == "Author-BaseLib") nonClashIdx = i;
            if (m.value("id").toString() == "Author-MainMod") clashIdx = i;
        }
        QVERIFY(nonClashIdx >= 0);
        QVERIFY(clashIdx >= 0);

        modList->forceActiveFocus();
        modList->setProperty("currentIndex", nonClashIdx);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTest::qWait(50);
        QVERIFY(!conflictDialog->property("opened").toBool());

        modList->setProperty("currentIndex", clashIdx);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_VERIFY(conflictDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(conflictDialog, "close"));
        QTRY_VERIFY(!conflictDialog->property("opened").toBool());
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void galeAndR2ModmanLoaderAndConfigFixesWork() {
        QTemporaryDir dir;

        // 1) MelonLoader v0.7+ using winhttp.dll proxy is detected everywhere.
        const QString melonDir = dir.filePath("melon-winhttp");
        QVERIFY(QDir().mkpath(melonDir + "/MelonLoader"));
        QVERIFY(write(melonDir + "/winhttp.dll", "PROXY"));
        QCOMPARE(GameDiscovery::detectLoaderType(melonDir, "Demo"), QString("MelonLoader"));
        ModEntry melonMod;
        melonMod.id = "custom-ml";
        melonMod.files = {"winhttp.dll", "MelonLoader/Dependencies/Bootstrap.dll"};
        QCOMPARE(StoreClient::loaderFamily(melonMod), QString("melonloader"));
        GameEntry melonGame;
        melonGame.id = "custom-ml-game";
        melonGame.installPath = melonDir;
        melonGame.loaderType = "MelonLoader";
        melonGame.isProton = true;
        const ProtonReport mlRep = ProtonBridge::inspect(melonGame, ProfileEntry{}, dir.filePath("data"));
        QVERIFY(mlRep.effectiveOverrides.contains("winhttp=n,b"));

        // 2) BepisLoader maps to bepinex family; dwrite.dll maps to dwrite=n,b.
        QCOMPARE(StoreClient::loaderFamily(QString("Resonite-BepisLoader")), QString("bepinex"));
        QCOMPARE(ProtonBridge::detectDllOverridesFromFiles({"bin/DWrite.dll"}, "Generic"), QStringList{"dwrite=n,b"});

        // 3) .forceproton forces Proton mode even when an ELF executable sits in the folder.
        const QString unityDir = dir.filePath("unity-forceproton");
        QVERIFY(QDir().mkpath(unityDir + "/Game_Data"));
        QVERIFY(write(unityDir + "/Game.x86_64", QByteArray("\x7f" "ELF\x02\x01\x01\x00", 8)));
        QVERIFY(GameDiscovery::inspectUnity(unityDir).nativeLinux);
        QVERIFY(write(unityDir + "/.forceproton", ""));
        QVERIFY(!GameDiscovery::inspectUnity(unityDir).nativeLinux);

        // 4) Infinite/NaN BepInEx config values stay safe strings instead of breaking numeric inputs.
        const QString cfgPath = dir.filePath("inf.cfg");
        QVERIFY(write(cfgPath,
                      "[General]\n"
                      "MaxRange = Infinity\n"
                      "MinRange = -Infinity\n"
                      "BadVal = NaN\n"
                      "NormalVal = 3.5\n"));
        const QList<ConfigField> fields = ConfigEditor::parseConfigFile(cfgPath);
        QCOMPARE(fields.size(), 4);
        QCOMPARE(fields[0].valueType, QString("string"));
        QCOMPARE(fields[1].valueType, QString("string"));
        QCOMPARE(fields[2].valueType, QString("string"));
        QCOMPARE(fields[3].valueType, QString("number"));
    }

    void stardewValleyModsGoWhereSmapiLooks() {
        QTemporaryDir dir;
        const GameEntry game = customGame(dir.filePath("Stardew Valley"), "SMAPI");
        const QString folder = game.installPath;
        QVERIFY(write(folder + "/Stardew Valley.dll", "GAME"));
        QVERIFY(write(folder + "/Content/Data/a.xnb", "GAMES OWN"));
        QCOMPARE(GameDiscovery::detectLoaderType(folder, "Stardew Valley"), QString("SMAPI"));
        Deployer deployer(dir.filePath("data"));

        // Comments, a comma too many and a byte order mark: SMAPI takes all of it.
        const QString patcher = dir.filePath("Content Patcher 2.4.0");
        QVERIFY(write(patcher + "/ContentPatcher/manifest.json",
                      "\xEF\xBB\xBF{ // a comment\n\"Name\": \"Content Patcher\", /* \"Name\": \"No\", */ \"Author\": \"A // B\",\n"
                      "\"Version\": \"2.4.0\", \"uniqueId\": \"Pathoschild.ContentPatcher\",\n"
                      "\"Dependencies\": [{\"UniqueID\": \"Some.Req\"}, {\"UniqueID\": \"Some.Opt\", \"IsRequired\": false},],\n}"));
        ModEntry mod;
        QVERIFY(deployer.installFromPath(game, "Default", patcher, {}, &mod));
        QCOMPARE(mod.name, QString("Content Patcher"));
        QCOMPARE(mod.author, QString("A // B"));
        QCOMPARE(mod.version, QString("2.4.0"));
        QCOMPARE(mod.provides, QStringList{"Pathoschild.ContentPatcher"});
        QCOMPARE(mod.dependencies, QStringList{"Some.Req"});
        const QString patcherId = mod.id;

        // Two mods in one download, one of which needs the other, with a note next to them.
        const QString pair = dir.filePath("Farm");
        QVERIFY(write(pair + "/Farm/[CP] Farm/manifest.json", "{\"UniqueID\":\"Me.Farm.CP\",\"ContentPackFor\":{\"UniqueID\":\"pathoschild.contentpatcher\"}}"));
        QVERIFY(write(pair + "/Farm/Farm Code/manifest.json", "{\"UniqueID\":\"Me.Farm\",\"Dependencies\":[{\"UniqueID\":\"Me.Farm.CP\"}]}"));
        QVERIFY(write(pair + "/Farm/read this.txt", "HI"));
        QVERIFY(deployer.installFromPath(game, "Default", pair, {}, &mod));
        QCOMPARE(mod.dependencies, QStringList{"pathoschild.contentpatcher"});

        // Without a folder of its own, and one that replaces the game's files.
        QVERIFY(write(dir.filePath("Loose/manifest.json"), "{\"UniqueID\":\"Me.Loose\"}"));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("Loose"), {}));
        QVERIFY(write(dir.filePath("Old/Content/Data/a.xnb"), "NEW"));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("Old"), {}));

        // Alternative Textures asks for exactly these names.
        const QString textures = dir.filePath("Barn");
        QVERIFY(write(textures + "/[AT] Barn/manifest.json", "{\"UniqueID\":\"Me.Barn\",\"ContentPackFor\":{\"UniqueID\":\"PeacefulEnd.AlternativeTextures\"}}"));
        QVERIFY(write(textures + "/[AT] Barn/textures/Big Barn/Texture_0.PNG", "PNG"));
        QVERIFY(write(textures + "/[AT] Barn/textures/Big Barn/Notes.txt", "TXT"));
        QVERIFY(deployer.installFromPath(game, "Default", textures, {}));

        DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok, qPrintable(res.message));
        QVERIFY2(res.notice.contains("needs SMAPI"), qPrintable(res.notice));
        for (const char *file : {"ContentPatcher/manifest.json", "[CP] Farm/manifest.json", "Farm Code/manifest.json", "Loose/manifest.json",
                                 "[AT] Barn/Textures/Big Barn/texture_0.png", "[AT] Barn/Textures/Big Barn/Notes.txt"})
            QVERIFY2(QFileInfo::exists(folder + "/Mods/" + file), file);
        QCOMPARE(read(folder + "/Content/Data/a.xnb"), QByteArray("NEW"));

        // Mods that the player put there count too.
        QVERIFY(write(folder + "/StardewModdingAPI.dll", "SMAPI"));
        QVERIFY(write(folder + "/Mods/Own/manifest.json", "{\"UniqueID\":\"PeacefulEnd.AlternativeTextures\"}"));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.notice.contains("Content Patcher needs Some.Req") && !res.notice.contains("Barn"), qPrintable(res.notice));

        QStringList needing;
        const QList<ModEntry> mods = deployer.loadState(game.id).findProfile("Default")->mods;
        for (const ModEntry &m : mods) {
            if (m.needs(*std::find_if(mods.cbegin(), mods.cend(), [&](const ModEntry &other) { return other.id == patcherId; })))
                needing << m.name;
        }
        QCOMPARE(needing, QStringList{"Farm"});

        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(read(folder + "/Content/Data/a.xnb"), QByteArray("GAMES OWN"));
        QCOMPARE(QDir(folder + "/Mods").entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"Own"});

        // SMAPI knows a mod by its UniqueID: a newer one from anywhere takes the place of the one there.
        const qsizetype count = mods.size();
        QVERIFY(write(dir.filePath("cp25/ContentPatcher/manifest.json"), R"({"Name":"Content Patcher","Version":"2.5.0","UniqueID":"Pathoschild.ContentPatcher"})"));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("cp25"), {}, &mod));
        QCOMPARE(mod.id, patcherId);
        QVERIFY(write(dir.filePath("cp26/ContentPatcher/manifest.json"), R"({"Name":"Content Patcher","Version":"2.6.0","UniqueID":"Pathoschild.ContentPatcher"})"));
        ModEntry fromNexus;
        fromNexus.id = "nexus-stardewvalley-1915-999";
        fromNexus.source = "nexus";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("cp26"), fromNexus, &mod));
        const QList<ModEntry> after = deployer.loadState(game.id).findProfile("Default")->mods;
        QCOMPARE(after.size(), count);
        QVERIFY(std::none_of(after.cbegin(), after.cend(), [&](const ModEntry &m) { return m.id == patcherId; }));
        const auto fromThere = std::find_if(after.cbegin(), after.cend(), [](const ModEntry &m) { return m.id == "nexus-stardewvalley-1915-999"; });
        QVERIFY(fromThere != after.cend() && fromThere->version == "2.6.0" && fromThere->source == "nexus");
    }

    void newVegasGetsXnvseAndSteamStartsTheGameThroughIt() {
        QTemporaryDir dir;
        // A stand-in for GitHub, with a newer xNVSE than the one Modbox knows
        const GithubTool &xnvse = *StoreClient::githubTool("xNVSE");
        QMap<QString, QByteArray> answers;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString web = "http://127.0.0.1:" + QString::number(server.serverPort());
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &answers] {
                const QByteArray body = answers.value(QString::fromLatin1(socket->readAll().split(' ').value(1)));
                socket->write(QByteArray("HTTP/1.1 ") + (body.isEmpty() ? "404 Not Found" : "200 OK") + "\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const QString release = dir.filePath("up/nvse");
        for (const char *f : {"nvse_loader.exe", "nvse_1_4.dll", "nvse_steam_loader.dll", "Data/NVSE/nvse_config.ini"})
            QVERIFY(write(release + "/" + f, QByteArray("xNVSE 6.5.0 ") + f));
        QCOMPARE(QProcess::execute("bsdtar", {"--format", "7zip", "-cf", dir.filePath("up/nvse_6_5_0.7z"), "-C", release, "nvse_loader.exe", "nvse_1_4.dll", "nvse_steam_loader.dll", "Data"}), 0);
        answers.insert("/xNVSE/NVSE/releases/download/6.5.0/nvse_6_5_0.7z", contents(dir.filePath("up/nvse_6_5_0.7z")));
        answers.insert("/repos/xNVSE/NVSE/releases/latest",
                       QJsonDocument(QJsonObject{{"tag_name", "6.5.0"}, {"assets", QJsonArray{QJsonObject{{"name", "nvse_6_5_0.7z"}, {"browser_download_url", web + "/xNVSE/NVSE/releases/download/6.5.0/nvse_6_5_0.7z"}}}}}).toJson());

        const QString game = dir.filePath("Fallout New Vegas");
        QVERIFY(write(game + "/FalloutNV.exe", "GAME") && write(game + "/FalloutNVLauncher.exe", "LAUNCHER") && write(game + "/Data/FalloutNV.esm", "ESM"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.setGithubUrls(web, web);
        QVERIFY(backend.addCustomGame("Fallout: New Vegas", game, "CreationEngine", "", "newvegas", ""));
        QVariantMap extender = backend.scriptExtender();
        QCOMPARE(extender.value("name").toString(), QString("xNVSE"));
        QVERIFY(!extender.value("present").toBool() && extender.value("automatic").toBool() && extender.value("startsFromSteam").toBool());

        backend.addScriptExtender();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        QVERIFY(backend.scriptExtender().value("present").toBool());
        const QVariantMap row = backend.mods().value(0).toMap();
        QCOMPARE(row.value("name").toString() + " " + row.value("version").toString(), QString("xNVSE 6.5.0"));

        // In the game, Steam's launcher starts the game through xNVSE, and undo brings it back.
        backend.deployActiveProfile();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError() && !backend.statusMessage().contains("NVSE"), qPrintable(backend.statusMessage()));
        QCOMPARE(read(game + "/FalloutNVLauncher.exe"), QByteArray("xNVSE 6.5.0 nvse_loader.exe"));
        QCOMPARE(read(game + "/nvse_1_4.dll"), QByteArray("xNVSE 6.5.0 nvse_1_4.dll"));
        QVERIFY(QFileInfo::exists(game + "/Data/NVSE/nvse_config.ini"));
        backend.undeployCurrentGame();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QCOMPARE(read(game + "/FalloutNVLauncher.exe"), QByteArray("LAUNCHER"));
        QVERIFY(!QFileInfo::exists(game + "/nvse_1_4.dll"));

        // Fallout 4's comes from Nexus Mods, so its page opens.
        const QString fo4 = dir.filePath("Fallout 4");
        QVERIFY(write(fo4 + "/Fallout4.exe", "GAME") && write(fo4 + "/Fallout4Launcher.exe", "LAUNCHER") && write(fo4 + "/Data/Fallout4.esm", "ESM"));
        QVERIFY(backend.addCustomGame("Fallout 4", fo4, "CreationEngine", "", "fallout4", ""));
        extender = backend.scriptExtender();
        QVERIFY(extender.value("name").toString() == "F4SE" && !extender.value("automatic").toBool());
        OpenedPages pages;
        backend.addScriptExtender();
        QCOMPARE(pages.urls, QStringList{"https://www.nexusmods.com/fallout4/mods/42147?tab=files"});
    }

    void eldenRingStartsThroughMe3AndTheGameStaysAsItCame() {
        QTemporaryDir dir;
        // A stand-in for GitHub, with me3's Linux release
        QMap<QString, QByteArray> answers;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString web = "http://127.0.0.1:" + QString::number(server.serverPort());
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &answers] {
                const QByteArray body = answers.value(QString::fromLatin1(socket->readAll().split(' ').value(1)));
                socket->write(QByteArray("HTTP/1.1 ") + (body.isEmpty() ? "404 Not Found" : "200 OK") + "\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const QString release = dir.filePath("up/me3");
        for (const char *f : {"bin/me3", "bin/win64/me3_mod_host.dll", "bin/win64/me3-launcher.exe", "eldenring-default.me3", "LICENSE-MIT"})
            QVERIFY(write(release + "/" + f, f));
        QCOMPARE(QProcess::execute("bsdtar", {"-czf", dir.filePath("up/me3-linux-amd64.tar.gz"), "-C", release, "."}), 0);
        answers.insert("/garyttierney/me3/releases/download/v0.13.1/me3-linux-amd64.tar.gz", contents(dir.filePath("up/me3-linux-amd64.tar.gz")));
        answers.insert("/repos/garyttierney/me3/releases/latest",
                       QJsonDocument(QJsonObject{{"tag_name", "v0.13.1"}, {"assets", QJsonArray{QJsonObject{{"name", "me3-linux-amd64.tar.gz"}, {"browser_download_url", web + "/garyttierney/me3/releases/download/v0.13.1/me3-linux-amd64.tar.gz"}}}}}).toJson());

        const QString game = dir.filePath("ELDEN RING");
        QVERIFY(write(game + "/Game/eldenring.exe", "GAME") && write(game + "/Game/regulation.bin", "REGULATION"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("it's data"), true); // A quote in the path, which TOML must read right
        backend.setGithubUrls(web, web);
        QVERIFY(backend.addCustomGame("ELDEN RING", game, "ME3", "", "eldenring", ""));
        QCOMPARE(backend.setupStep(), QString("setup"));
        backend.runOneClickSetup();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        QCOMPARE(backend.setupStep(), QString("ready"));
        QCOMPARE(backend.mods().value(0).toMap().value("version").toString(), QString("0.13.1"));

        // A DLL mod, a mod of game files, and one packed for Mod Engine 2
        const QString coop = dir.filePath("mods/coop");
        QVERIFY(write(coop + "/SeamlessCoop/ersc.dll", "DLL") && write(coop + "/SeamlessCoop/ersc_settings.ini", "INI")
                && write(coop + "/ersc_launcher.exe", "EXE"));
        const QString weapons = dir.filePath("mods/weapons");
        QVERIFY(write(weapons + "/regulation.bin", "R") && write(weapons + "/parts/wp_a_0100.partsbnd.dcx", "P"));
        const QString old = dir.filePath("mods/old's");
        QVERIFY(write(old + "/modengine2/bin/modengine2.dll", "ME2") && write(old + "/launchmod_eldenring.bat", "BAT")
                && write(old + "/mod/menu/hi_rez.tpf.dcx", "M") && write(old + "/dinput8.dll", "EML"));
        for (const QString &m : {coop, weapons, old}) {
            backend.handleDroppedUrls({QUrl::fromLocalFile(m)});
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        }
        QCOMPARE(backend.mods().size(), 4);

        backend.deployActiveProfile();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        // Nothing went into the game.
        QDirIterator inGame(game, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
        QStringList there;
        while (inGame.hasNext())
            there << QDir(game).relativeFilePath(inGame.next());
        there.sort();
        QCOMPARE(there, (QStringList{"Game", "Game/eldenring.exe", "Game/regulation.bin"}));

        const QString profile = QString::fromUtf8(read(dir.filePath("it's data/me3/custom-elden-ring.me3")));
        QVERIFY2(profile.startsWith("profileVersion = \"v1\"\n\n[[supports]]\ngame = 'eldenring'\n"), qPrintable(profile));
        const QString staging = dir.filePath("it's data/staging/custom-elden-ring");
        QVERIFY2(profile.contains("[[natives]]\npath = \"" + staging + "/coop@"), qPrintable(profile));
        QVERIFY(profile.contains("/SeamlessCoop/ersc.dll\"\n"));
        QVERIFY2(QRegularExpression("\\[\\[packages\\]\\]\nid = 'weapons'\npath = \"" + QRegularExpression::escape(staging) + "/weapons@[^/\"]*\"\n").match(profile).hasMatch(), qPrintable(profile));
        // Mod Engine 2 and its dinput8.dll stay out.
        QVERIFY2(profile.contains("path = \"" + staging + "/olds@"), qPrintable(profile));
        QVERIFY(profile.contains("/mod\"\n") && !profile.contains("modengine2") && !profile.contains("dinput8") && !profile.contains("/bin/me3"));
        QCOMPARE(profile.count("[[packages]]"), 2);
        QCOMPARE(profile.count("[[natives]]"), 1);

        // Play Original: the list goes, and Steam starts the game as it came.
        backend.undeployCurrentGame();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY(!QFileInfo::exists(dir.filePath("it's data/me3/custom-elden-ring.me3")));
    }

    void unrealModsLaidOutLikeTheGameKeepTheirPlaces() {
        QTemporaryDir dir;
        const QString game = dir.filePath("Palworld");
        QVERIFY(write(game + "/Palworld.exe", "GAME") && write(game + "/Pal/Binaries/Win64/Palworld-Win64-Shipping.exe", "GAME")
                && write(game + "/Pal/Content/Paks/Pal-Windows.pak", "PAK"));
        GameEntry g;
        g.id = "steam-1623730";
        g.title = "Palworld";
        g.installPath = game;
        g.loaderType = "UE4SS";
        // As BasesPlus comes from Thunderstore: a blueprint mod with a UE4SS script beside it.
        const QString mod = dir.filePath("BasesPlus");
        for (const char *f : {"Pal/Binaries/Win64/Mods/BasesPlus/Enabled.txt", "Pal/Binaries/Win64/Mods/BasesPlus/Scripts/main.lua",
                              "Pal/Content/Paks/LogicMods/BasesPlus.modconfig.json", "Pal/Content/Paks/LogicMods/BasesPlus.pak", "icon.png",
                              "manifest.json", "README.md"})
            QVERIFY(write(mod + "/" + f, f));
        Deployer deployer(dir.filePath("data"));
        QString err;
        ModEntry hint;
        hint.id = "PalModders-BasesPlus";
        QVERIFY2(deployer.installFromPath(g, "Default", mod, hint, nullptr, &err), qPrintable(err));
        QVERIFY(deployer.deployProfile(g, "Default").ok);
        QCOMPARE(read(game + "/Pal/Content/Paks/LogicMods/BasesPlus.pak"), QByteArray("Pal/Content/Paks/LogicMods/BasesPlus.pak"));
        QVERIFY(QFileInfo(game + "/Pal/Content/Paks/LogicMods/BasesPlus.modconfig.json").isSymLink());
        QCOMPARE(read(game + "/Pal/Binaries/Win64/ue4ss/Mods/BasesPlus/Scripts/main.lua"), QByteArray("Pal/Binaries/Win64/Mods/BasesPlus/Scripts/main.lua"));
        QVERIFY(QFileInfo(game + "/Pal/Binaries/Win64/ue4ss/Mods/BasesPlus/Enabled.txt").isSymLink());
        QVERIFY(!QFileInfo::exists(game + "/Pal/Content/Paks/~mods"));
        QVERIFY(!QFileInfo::exists(game + "/icon.png"));
        QVERIFY(deployer.undeploy(g, false).ok);
        QVERIFY(!QFileInfo::exists(game + "/Pal/Content/Paks/LogicMods/BasesPlus.pak"));

        // With an older UE4SS beside the game's program, its scripts go to Mods there.
        QVERIFY(write(game + "/Pal/Binaries/Win64/UE4SS.dll", "UE4SS 2"));
        QVERIFY(deployer.deployProfile(g, "Default").ok);
        QVERIFY(QFileInfo(game + "/Pal/Binaries/Win64/Mods/BasesPlus/Scripts/main.lua").isSymLink());
        QVERIFY(deployer.undeploy(g, false).ok);
        QCOMPARE(read(game + "/Pal/Binaries/Win64/UE4SS.dll"), QByteArray("UE4SS 2"));
    }

    void logWindowFindsHell2ModdingAndXnvse() {
        QTemporaryDir dir;
        GameEntry hades;
        hades.id = "steam-1145350";
        hades.installPath = dir.filePath("Hades II");
        hades.loaderType = "ReturnOfModding";
        QVERIFY(write(hades.installPath + "/Ship/ReturnOfModding/LogOutput.log", "[INFO] Hell2Modding loaded"));
        QList<LoaderLogEntry> logs = LogReader::discoverLogs(hades);
        QVERIFY(logs.size() == 1 && logs.first().label == "Return of Modding");
        GameEntry nv;
        nv.id = "steam-22380";
        nv.installPath = dir.filePath("Fallout New Vegas");
        nv.loaderType = "CreationEngine";
        QVERIFY(write(nv.installPath + "/nvse.log", "NVSE runtime"));
        logs = LogReader::discoverLogs(nv);
        QVERIFY(logs.size() == 1 && logs.first().label == "xNVSE");
    }

    void hadesTwoModsGoWhereReturnOfModdingLooks() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Hades II"), "ReturnOfModding");
        QVERIFY(write(game.installPath + "/Ship/Hades2.exe", "MZ"));
        QVERIFY(write(game.installPath + "/Content/Game/a.sjson", "GAMES OWN"));
        QCOMPARE(GameDiscovery::loaderTypeFor("Generic", "hades-ii"), QString("ReturnOfModding"));
        Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &id, const QStringList &files) {
            const QString folder = dir.filePath(id);
            for (const QString &f : files)
                write(folder + "/" + f, (id + " " + f).toUtf8());
            ModEntry hint, mod;
            hint.id = id;
            hint.source = QStringLiteral("thunderstore");
            if (!deployer.installFromPath(game, "Default", folder, hint, &mod))
                return QStringList{"failed"};
            QStringList files2 = mod.files;
            files2.sort();
            return files2;
        };
        // Hell2Modding: only its DLL goes into the game, next to the program.
        QCOMPARE(add("Hell2Modding-Hell2Modding", {"ReturnOfModdingPack/d3d12.dll", "manifest.json", "README.md", "icon.png"}), QStringList{"Ship/d3d12.dll"});
        QCOMPARE(StoreClient::loaderFamily("Hell2Modding-Hell2Modding"), QString("return-of-modding"));
        // A mod: all of it in a folder named like it, its manifest too, and its data and settings beside it.
        QCOMPARE(add("SGG_Modding-ModUtil", {"main.lua", "manifest.json", "lib/a.lua", "plugins_data/cache/x.bin", "config/ModUtil.cfg"}),
                 (QStringList{"Ship/ReturnOfModding/config/SGG_Modding-ModUtil/ModUtil.cfg", "Ship/ReturnOfModding/plugins/SGG_Modding-ModUtil/lib/a.lua",
                              "Ship/ReturnOfModding/plugins/SGG_Modding-ModUtil/main.lua", "Ship/ReturnOfModding/plugins/SGG_Modding-ModUtil/manifest.json",
                              "Ship/ReturnOfModding/plugins_data/SGG_Modding-ModUtil/cache/x.bin"}));
        // Zipped in a folder of its own, or with the plugins folder already there.
        QCOMPARE(add("Me-Wrapped", {"Wrapped/main.lua", "Wrapped/manifest.json"}),
                 (QStringList{"Ship/ReturnOfModding/plugins/Me-Wrapped/main.lua", "Ship/ReturnOfModding/plugins/Me-Wrapped/manifest.json"}));
        QCOMPARE(add("Me-Deep", {"plugins/main.lua", "manifest.json"}),
                 (QStringList{"Ship/ReturnOfModding/plugins/Me-Deep/main.lua", "Ship/ReturnOfModding/plugins/Me-Deep/manifest.json"}));

        DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok, qPrintable(res.message));
        QCOMPARE(read(game.installPath + "/Ship/d3d12.dll"), QByteArray("Hell2Modding-Hell2Modding ReturnOfModdingPack/d3d12.dll"));
        QCOMPARE(read(game.installPath + "/Ship/ReturnOfModding/plugins/SGG_Modding-ModUtil/main.lua"), QByteArray("SGG_Modding-ModUtil main.lua"));
        // What the loader writes while the game runs stays; the rest goes.
        QVERIFY(write(game.installPath + "/Ship/ReturnOfModding/LogOutput.log", "LOG"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QVERIFY(!QFileInfo::exists(game.installPath + "/Ship/d3d12.dll"));
        QVERIFY(!QFileInfo::exists(game.installPath + "/Ship/ReturnOfModding/plugins"));
        QCOMPARE(read(game.installPath + "/Content/Game/a.sjson"), QByteArray("GAMES OWN"));
    }

    void stardewModsFindUpdatesWhereSmapiDoes() {
        // What smapi.io answers: only a web page counts as where to get it.
        bool understood = false;
        const QHash<QString, SmapiUpdate> said = readSmapiUpdates(
            R"([{"id":"Me.A","suggestedUpdate":{"version":"1.1.0","url":"https://www.nexusmods.com/stardewvalley/mods/5"}},{"id":"Me.B","errors":[]},)"
            R"({"id":"Me.C","suggestedUpdate":{"version":"2.0.0","url":"file:///etc/passwd"}}])",
            &understood);
        QVERIFY(understood);
        QCOMPARE(said.size(), 2);
        QCOMPARE(said.value("me.a").version, QString("1.1.0"));
        QVERIFY(said.value("me.c").url.isEmpty());
        readSmapiUpdates("<html>", &understood);
        QVERIFY(!understood);

        QTemporaryDir dir;
        QByteArray question;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &question] {
                question += socket->readAll();
                if (!question.contains("\r\n\r\n{") || !question.endsWith('}'))
                    return; // Not all of it yet
                const QByteArray body = question.startsWith("POST /api/v4.0.0/mods ")
                                            ? R"([{"id":"Me.Farm","suggestedUpdate":{"version":"1.1.0","url":"https://www.nexusmods.com/stardewvalley/mods/5"}},{"id":"Me.Farm.CP","errors":[]}])"
                                            : QByteArray();
                socket->write(QByteArray("HTTP/1.1 ") + (body.isEmpty() ? "404 Not Found" : "200 OK") + "\r\nContent-Type: application/json\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const QString game = dir.filePath("Stardew Valley");
        QVERIFY(write(game + "/Stardew Valley.dll", "GAME"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.setSmapiUrl("http://127.0.0.1:" + QString::number(server.serverPort()) + "/api");
        QVERIFY(backend.addCustomGame("Stardew Valley", game, "SMAPI", "", "stardewvalley", ""));
        QVERIFY(write(dir.filePath("Farm/Farm/manifest.json"), R"({"Name":"Farm","Version":"1.0.0","UniqueID":"Me.Farm","UpdateKeys":["Nexus:5"]})"));
        QVERIFY(write(dir.filePath("Farm/[CP] Farm/manifest.json"), R"({"Name":"Farm CP","Version":"1.0.0","UniqueID":"Me.Farm.CP","ContentPackFor":{"UniqueID":"Me.Farm"}})"));
        QVERIFY(backend.installLocalMod(dir.filePath("Farm")));
        QVERIFY(backend.canCheckUpdates());

        backend.checkModUpdates();
        QTRY_VERIFY_WITH_TIMEOUT(backend.statusMessage().contains("one mod"), 20000);
        QVERIFY(question.contains(R"("updateKeys":["Nexus:5"])") && question.contains("Me.Farm.CP"));
        QCOMPARE(backend.outdatedModCount(), 1);
        const QVariantMap row = backend.mods().value(0).toMap();
        QVERIFY(row.value("updateAvailable").toBool());
        QCOMPARE(row.value("latestVersion").toString(), QString("1.1.0"));

        // Without a Nexus key, the page opens, and what comes from there takes the old one's place.
        OpenedPages pages;
        backend.updateMod(row.value("id").toString());
        QCOMPARE(pages.urls, QStringList{"https://www.nexusmods.com/stardewvalley/mods/5"});
        QVERIFY(write(dir.filePath("Farm 1.1/Farm/manifest.json"), R"({"Name":"Farm","Version":"1.1.0","UniqueID":"Me.Farm","UpdateKeys":["Nexus:5"]})"));
        QVERIFY(backend.installLocalMod(dir.filePath("Farm 1.1")));
        QCOMPARE(backend.mods().size(), 1);
        QCOMPARE(backend.outdatedModCount(), 0);

        // An answer that isn't one doesn't say that all is well.
        backend.setSmapiUrl("http://127.0.0.1:" + QString::number(server.serverPort()) + "/nothing");
        question.clear();
        backend.checkModUpdates();
        QTRY_VERIFY_WITH_TIMEOUT(backend.statusMessage().contains("SMAPI's update server"), 20000);
        QVERIFY(backend.statusError());
    }

    void smapiGoesInAndOutOfTheGame() {
        QTemporaryDir dir;
        const GameEntry game = customGame(dir.filePath("Stardew Valley"), "SMAPI");
        const QString folder = game.installPath, installer = dir.filePath("installer"), payload = dir.filePath("payload");
        QVERIFY(write(folder + "/StardewValley", "#!/bin/sh\necho game"));
        QVERIFY(write(folder + "/Stardew Valley.deps.json", "LIST 1"));
        for (const char *file : {"StardewModdingAPI", "StardewModdingAPI.dll", "StardewModdingAPI.runtimeconfig.json", "smapi-internal/config.json",
                                 "Mods/ConsoleCommands/manifest.json"})
            QVERIFY(write(payload + "/" + file, QByteArray("S1 ") + file));
        QVERIFY(write(payload + "/unix-launcher.sh", "#!/bin/sh\necho smapi"));
        const auto pack = [&](const QString &version) {
            const QString top = installer + "/SMAPI " + version + " installer/internal/linux";
            QDir(installer).removeRecursively();
            QFile::remove(dir.filePath("smapi.zip"));
            return QDir().mkpath(top) && QProcess::execute("bsdtar", {"--format", "zip", "-cf", top + "/install.dat", "-C", payload, "."}) == 0
                   && QProcess::execute("bsdtar", {"--format", "zip", "-cf", dir.filePath("smapi.zip"), "-C", installer, "."}) == 0;
        };
        QVERIFY(pack("4.5.2"));
        Deployer deployer(dir.filePath("data"));
        ModEntry mod;
        QString error;
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("smapi.zip"), {}, &mod, &error), qPrintable(error));
        QCOMPARE(mod.id, QString("Pathoschild-SMAPI"));
        QCOMPARE(mod.version, QString("4.5.2"));
        QCOMPARE(StoreClient::loaderFamily(mod), QString("smapi"));

        const auto before = folderContents(folder);
        DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.isEmpty(), qPrintable(res.message + res.notice));
        // SMAPI finds the game from where its own files really are, so these are no links.
        for (const char *file : {"StardewModdingAPI", "StardewModdingAPI.dll", "StardewModdingAPI.runtimeconfig.json", "StardewModdingAPI.deps.json"})
            QVERIFY2(QFileInfo(folder + "/" + file).isFile() && !QFileInfo(folder + "/" + file).isSymLink(), file);
        QVERIFY(QFileInfo(folder + "/StardewModdingAPI").isExecutable() && QFileInfo(folder + "/StardewValley").isExecutable());
        QCOMPARE(read(folder + "/StardewModdingAPI.deps.json"), QByteArray("LIST 1"));
        QVERIFY(read(folder + "/StardewValley").contains("smapi"));
        QVERIFY(QFileInfo(folder + "/smapi-internal/config.json").isSymLink());

        // Cut short in the middle of a copy.
        QVERIFY(write(folder + "/StardewModdingAPI.dll.modbox-part", "S1"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(folderContents(folder), before);

        // The game was updated, and then SMAPI.
        QVERIFY(write(folder + "/Stardew Valley.deps.json", "LIST 2"));
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QCOMPARE(read(folder + "/StardewModdingAPI.deps.json"), QByteArray("LIST 2"));
        QVERIFY(write(payload + "/StardewModdingAPI.dll", "S2") && pack("4.6.0"));
        // This time from a collection, which knows it by its number on Nexus.
        QVERIFY(deployer.updateState(game.id, [](GameModState &state) {
            WantedFile file;
            file.domain = "stardewvalley";
            file.modId = "2400";
            file.fileId = "7";
            state.findProfile("Default")->wanted.append(file);
            return true;
        }));
        ModEntry asked;
        asked.id = "nexus-stardewvalley-2400-7";
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("smapi.zip"), asked, &mod));
        QVERIFY(deployer.loadState(game.id).findProfile("Default")->wanted.isEmpty());
        QCOMPARE(mod.version, QString("4.6.0"));
        QCOMPARE(deployer.loadState(game.id).findProfile("Default")->mods.size(), 1);
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QCOMPARE(read(folder + "/StardewModdingAPI.dll"), QByteArray("S2"));

        // Put in by hand on top of it: that one is the player's.
        QVERIFY(QFile::remove(folder + "/StardewModdingAPI.dll") && write(folder + "/StardewModdingAPI.dll", "BY HAND"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(read(folder + "/StardewModdingAPI.dll"), QByteArray("BY HAND"));
        // The same file as Modbox's, not set aside yet when a deploy was cut short.
        QVERIFY(write(folder + "/StardewModdingAPI.dll", "S2"));
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QVERIFY(QFile::remove(folder + "/StardewModdingAPI.dll")
                && QFile::rename(dir.filePath("data/backups/" + game.id + "/StardewModdingAPI.dll"), folder + "/StardewModdingAPI.dll"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(read(folder + "/StardewModdingAPI.dll"), QByteArray("S2"));

        // The Windows version needs another SMAPI.
        QVERIFY(write(folder + "/Stardew Valley.exe", "MZ"));
        QVERIFY(!deployer.installFromPath(game, "Default", dir.filePath("smapi.zip"), {}, nullptr, &error));
        QVERIFY2(error.contains("Windows version"), qPrintable(error));
    }

    void cyberpunkModsFindTheirFolders() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Cyberpunk 2077"), "REDengine");
        game.nexusDomain = "cyberpunk2077";
        game.isProton = true;
        QVERIFY(QDir().mkpath(game.installPath + "/archive/pc/content") && QDir().mkpath(game.installPath + "/r6/config"));
        Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &name, const QStringList &files) {
            for (const QString &file : files) {
                if (!write(dir.filePath(name + "/" + file), name.toUtf8()))
                    return QStringList();
            }
            ModEntry mod;
            return deployer.installFromPath(game, "Default", dir.filePath(name), {}, &mod) ? mod.files : QStringList();
        };
        using Files = QStringList;
        QCOMPARE(add("whole", {"archive/pc/patch/a.archive", "r6/scripts/M/i.reds", "red4ext/plugins/P/p.dll", "pictures/p.png", "readme.txt"}),
                 (Files{"archive/pc/mod/a.archive", "r6/scripts/M/i.reds", "red4ext/plugins/P/p.dll"}));
        QCOMPARE(add("loose", {"hair.archive", "hair.xl"}), (Files{"archive/pc/mod/hair.archive", "archive/pc/mod/hair.xl"}));
        QCOMPARE(add("wrapped", {"My Mod/car.archive", "My Mod/car.txt"}), (Files{"archive/pc/mod/car.archive"}));
        QCOMPARE(add("framework", {"bin/x64/version.dll", "bin/x64/plugins/cyber_engine_tweaks.asi"}),
                 (Files{"bin/x64/plugins/cyber_engine_tweaks.asi", "bin/x64/version.dll"}));
        QCOMPARE(add("odd", {"something.bin"}), (Files{"something.bin"})); // Better there than lost without a word
        // Two colors of one mod: only one may go in.
        QCOMPARE(modParts({"Red/archive/pc/mod/c.archive", "Blue/archive/pc/mod/c.archive"}, "Cyberpunk"), (Files{"Blue", "Red"}));
        QCOMPARE(modParts({"Loud/info.json", "Loud/archives/l.archive", "Loud/customSounds/a.wav"}, "Cyberpunk"), Files{});
        QCOMPARE(modParts({"Red/mods/Red/info.json", "Red/mods/Red/archives/c.archive", "Blue/mods/Blue/info.json", "Blue/mods/Blue/archives/c.archive"}, "Cyberpunk"),
                 (Files{"Blue", "Red"}));
        QCOMPARE(add("colors", {"Red/c.archive", "Blue/c.archive"}), (Files{"archive/pc/mod/c.archive"}));

        // The game leaves out a mod whose framework is missing, without a word.
        DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY(res.ok);
        QVERIFY2(res.notice.contains("whole needs RED4ext, whole needs redscript, loose needs ArchiveXL"), qPrintable(res.notice));
        QVERIFY2(!res.notice.contains("Cyber Engine Tweaks"), qPrintable(res.notice));
        QVERIFY(!add("red4ext-1.32.1", {"bin/x64/winmm.dll", "red4ext/RED4ext.dll"}).isEmpty());
        QVERIFY(!add("ArchiveXL-1.29.1", {"red4ext/plugins/ArchiveXL/ArchiveXL.dll", "red4ext/plugins/ArchiveXL/Bundle/Own.xl"}).isEmpty());
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.contains("whole needs redscript") && !res.notice.contains("RED4ext") && !res.notice.contains("ArchiveXL"), qPrintable(res.notice));
        QVERIFY(write(game.installPath + "/engine/tools/scc.exe", "put there by hand"));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && !res.notice.contains("needs"), qPrintable(res.notice));

        // Mods for REDmod: the game's own folder for them is only read through its REDmod DLC.
        QCOMPARE(add("pretty", {"mods/Pretty/info.json", "mods/Pretty/archives/p.archive", "mods/Pretty/archives/p.archive.xl", "readme.txt"}),
                 (Files{"archive/pc/mod/p.archive", "archive/pc/mod/p.archive.xl"}));
        QCOMPARE(add("loud", {"Loud/info.json", "Loud/archives/l.archive", "Loud/customSounds/a.wav"}),
                 (Files{"mods/Loud/archives/l.archive", "mods/Loud/customSounds/a.wav", "mods/Loud/info.json"}));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.contains("loud needs REDmod") && !res.notice.contains("pretty"), qPrintable(res.notice));
        QVERIFY(write(game.installPath + "/tools/redmod/bin/redMod.exe", "the DLC"));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && !res.notice.contains("needs"), qPrintable(res.notice));
        const ProtonReport proton = ProtonBridge::inspect(game, *deployer.loadState(game.id).findProfile("Default"), dir.filePath("data"));
        QVERIFY(proton.effectiveOverrides.contains("winmm=n,b") && proton.effectiveOverrides.contains("version=n,b"));
    }

    void cyberpunkSetupBringsItsToolsFromGithub() {
        // What GitHub says about a release: only the tool's own file of its own repo counts.
        const GithubTool &red4ext = *StoreClient::githubTool("RED4ext");
        const auto release = [](const QString &tag, const QStringList &files, const QString &web, const QString &repo, bool pre = false) {
            QJsonArray assets;
            for (const QString &file : files)
                assets.append(QJsonObject{{"name", file}, {"browser_download_url", web + "/" + repo + "/releases/download/" + tag + "/" + file}});
            return QJsonDocument(QJsonObject{{"tag_name", tag}, {"prerelease", pre}, {"assets", assets}}).toJson();
        };
        StorePackage pkg = StoreClient::githubPackage(red4ext, release("v1.40.0", {"red4ext-symbols-1.40.0.zip", "red4ext-1.40.0.zip"}, "https://github.com", "wopss/RED4ext"));
        QCOMPARE(pkg.latestVersion, QString("1.40.0"));
        QCOMPARE(pkg.downloadUrl, QString("https://github.com/wopss/RED4ext/releases/download/v1.40.0/red4ext-1.40.0.zip"));
        QCOMPARE(pkg.fullName, QString("red4ext"));
        QVERIFY(StoreClient::githubPackage(red4ext, release("v1.40.0", {"red4ext-1.40.0.zip"}, "https://github.com", "wopss/RED4ext", true)).fullName.isEmpty());
        QVERIFY(StoreClient::githubPackage(red4ext, release("v1.40.0", {"red4ext-1.40.0.zip"}, "https://github.com", "evil/RED4ext")).fullName.isEmpty());
        QVERIFY(StoreClient::githubPackage(red4ext, release("nightly", {"red4ext-1.40.0.zip"}, "https://github.com", "wopss/RED4ext")).fullName.isEmpty());
        QVERIFY(StoreClient::githubPackage(red4ext, "<html>").fullName.isEmpty());

        // A stand-in for GitHub, where one tool can't be asked about
        QTemporaryDir dir;
        QMap<QString, QByteArray> answers;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString web = "http://127.0.0.1:" + QString::number(server.serverPort());
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &answers] {
                const QByteArray body = answers.value(QString::fromLatin1(socket->readAll().split(' ').value(1)));
                socket->write(QByteArray("HTTP/1.1 ") + (body.isEmpty() ? "404 Not Found" : "200 OK") + "\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const QMap<QString, QStringList> inside = {{"red4ext", {"bin/x64/winmm.dll", "red4ext/RED4ext.dll"}}, {"cet", {"bin/x64/version.dll", "bin/x64/plugins/cyber_engine_tweaks/a.lua"}},
                                                   {"redscript", {"engine/tools/scc.exe", "engine/config/base/scripts.ini"}}, {"ArchiveXL", {"red4ext/plugins/ArchiveXL/ArchiveXL.dll"}},
                                                   {"TweakXL", {"red4ext/plugins/TweakXL/TweakXL.dll"}}, {"Codeware", {"red4ext/plugins/Codeware/Codeware.dll"}}};
        const auto offer = [&](const GithubTool &tool, const QString &version, bool viaApi) {
            QString file = QUrl(tool.url).fileName().replace(tool.version, version);
            if (tool.id == "cet")
                file = "cet_" + QString(version).replace('.', '_') + ".zip";
            const QString tag = (tool.id == "Pathoschild-SMAPI" ? "" : "v") + version, folder = dir.filePath("up/" + tool.id + "-" + version);
            for (const QString &f : inside.value(tool.id))
                write(folder + "/" + f, (tool.id + " " + version).toUtf8());
            zip(folder, folder + ".zip");
            answers.insert("/" + tool.repo + "/releases/download/" + tag + "/" + file, contents(folder + ".zip"));
            if (viaApi)
                answers.insert("/repos/" + tool.repo + "/releases/latest", release(tag, {file}, web, tool.repo));
        };
        for (const GithubTool &tool : StoreClient::cyberpunkTools())
            offer(tool, tool.id == "TweakXL" ? tool.version : tool.id == "red4ext" ? "1.40.0" : tool.version, tool.id != "TweakXL");

        const QString game = dir.filePath("Cyberpunk 2077");
        QVERIFY(write(game + "/bin/x64/Cyberpunk2077.exe", peHeader(0x8664)) && QDir().mkpath(game + "/archive/pc/content"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        backend.setGithubUrls(web, web);
        QVERIFY(backend.addCustomGame("Cyberpunk 2077", game, "REDengine", "", "cyberpunk2077", ""));
        QCOMPARE(backend.setupStep(), QString("setup"));
        backend.runOneClickSetup();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        QStringList got;
        for (const QVariant &mod : backend.mods())
            got << mod.toMap().value("name").toString() + " " + mod.toMap().value("version").toString();
        got.sort();
        QCOMPARE(got, (QStringList{"ArchiveXL 1.29.1", "Codeware 1.22.2", "Cyber Engine Tweaks 1.39.2", "RED4ext 1.40.0", "TweakXL 1.13.1", "redscript 1.0.5"}));
        QCOMPARE(read(game + "/red4ext/RED4ext.dll"), QByteArray("red4ext 1.40.0"));
        QCOMPARE(read(game + "/red4ext/plugins/TweakXL/TweakXL.dll"), QByteArray("TweakXL 1.13.1")); // What Modbox knows, when GitHub doesn't answer
        QVERIFY(QFileInfo::exists(game + "/engine/tools/scc.exe") && QFileInfo::exists(game + "/bin/x64/version.dll"));

        // A newer one shows as an update, and takes the old one's place.
        offer(red4ext, "1.41.0", true);
        backend.checkModUpdates();
        QTRY_VERIFY_WITH_TIMEOUT(backend.outdatedModCount() == 1, 20000);
        QTRY_VERIFY(backend.statusMessage().contains("one mod"));
        backend.updateMod("red4ext");
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 20000);
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        QCOMPARE(backend.mods().size(), 6);
        QCOMPARE(read(game + "/red4ext/RED4ext.dll"), QByteArray("red4ext 1.41.0"));
        QCOMPARE(backend.outdatedModCount(), 0);
    }

    void baldursGate3ListKeepsWhatThePlayerAdded() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("BG3"), "BG3");
        game.protonPrefix = dir.filePath("pfx");
        game.isProton = true;
        const QString larian = game.protonPrefix + "/drive_c/users/steamuser/AppData/Local/Larian Studios/Baldur's Gate 3";
        const QString list = larian + "/PlayerProfiles/Public/modsettings.lsx";
        QVERIFY(write(game.installPath + "/bin/bg3.exe", "MZ"));
        QCOMPARE(GameDiscovery::detectLoaderType(game.installPath, "x"), QString("BG3"));
        Deployer deployer(dir.filePath("data"));
        const QString base = "11111111-1111-1111-1111-111111111111", child = "22222222-2222-2222-2222-222222222222",
                      own = "33333333-3333-3333-3333-333333333333", later = "44444444-4444-4444-4444-444444444444";
        const auto add = [&](const QString &name, const QByteArray &pak) {
            return write(dir.filePath(name + "/" + name + ".pak"), pak) && deployer.installFromPath(game, "Default", dir.filePath(name), {});
        };
        QVERIFY(add("Child", bg3Pak({{"Mods/Child/meta.lsx", bg3Meta("Child", child, base)}})));
        QVERIFY(add("Base", bg3Pak({{"Mods/Base/meta.lsx", bg3Meta("Base", base)}})));
        QVERIFY(add("Textures", bg3Pak({{"Mods/Tex/meta.lsx", bg3Meta("Tex", later)}, {"Public/Shared/a.dds", "DDS"}})) == true);
        QVERIFY(write(dir.filePath("SE/DWrite.dll"), "SE") && write(dir.filePath("SE/Generated/a.gr2"), "GR2"));
        QVERIFY(deployer.installFromPath(game, "Default", dir.filePath("SE"), {}));

        // Before the first start there is nowhere to put them.
        DeployResult res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.contains("Start the game once"), qPrintable(res.message + res.notice));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));

        // The game has no list yet: Modbox makes one, and takes it away again.
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.isEmpty(), qPrintable(res.message + res.notice));
        bool readable = false;
        const QString gustav = bg3ListIds(emptyBg3List(), &readable).value(0);
        QVERIFY(readable);
        QCOMPARE(bg3ListIds(read(list), &readable).mid(1, 2), (QStringList{base, child})); // What is needed goes first
        QVERIFY(QFileInfo(larian + "/Mods/Child.pak").isSymLink());
        QVERIFY(QFileInfo::exists(game.installPath + "/bin/DWrite.dll") && QFileInfo::exists(game.installPath + "/Data/Generated/a.gr2"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QVERIFY(!QFileInfo::exists(larian) && !QFileInfo::exists(game.installPath + "/Data"));

        // The player's own mods stay in the list and in their order.
        Bg3Mod mine;
        mine.id = own;
        mine.name = mine.folder = "Mine \"&\" <co>";
        const QByteArray before = addToBg3List(emptyBg3List(), {mine}).replace("\n", "\r\n");
        QVERIFY(write(list, before) && write(larian + "/Mods/Mine.pak", "MINE") && write(larian + "/Mods/base.pak", "ALSO MINE"));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(res.ok && res.notice.contains("base.pak"), qPrintable(res.notice)); // There already, so left alone
        QCOMPARE(bg3ListIds(read(list), &readable).mid(0, 3), (QStringList{gustav, own, child}));
        QVERIFY(QFile::remove(larian + "/Mods/base.pak"));
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(read(list), before);
        QCOMPARE(QDir(larian + "/Mods").entryList(QDir::Files | QDir::System), QStringList{"Mine.pak"});

        // Something the player adds while the mods are on survives too.
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        Bg3Mod another;
        another.id = QStringLiteral("55555555-5555-5555-5555-555555555555");
        another.name = another.folder = "Another";
        QVERIFY(write(list, addToBg3List(read(list), {another})));
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(bg3ListIds(read(list), &readable), (QStringList{gustav, own, another.id}));

        // A list that makes no sense is the player's to sort out.
        QVERIFY(write(list, "<save><region"));
        res = deployer.deployProfile(game, "Default", false);
        QVERIFY2(!res.ok && res.message.contains("modsettings.lsx"), qPrintable(res.message));
        QCOMPARE(read(list), QByteArray("<save><region"));
        QVERIFY(!QFileInfo(larian + "/Mods/Child.pak").isSymLink());
    }

    void damagedPaksAreLeftAlone() {
        const QByteArray text = "abcabcabcabcabcabcabcabc and more";
        QVERIFY(unpackLz4("\x35" "abc" "\x03", 12).isEmpty()); // Ends in the middle
        QCOMPARE(unpackLz4(QByteArray("\x35" "abc" "\x03\x00", 6), 12), QByteArray("abcabcabcabc"));
        QCOMPARE(unpackLz4(QByteArray("\xF0\x12", 2) + text, text.size()), text);
        QVERIFY(unpackLz4(QByteArray("\x35" "abc" "\x09\x00", 6), 12).isEmpty()); // Looks back before the start
        QVERIFY(unpackLz4(QByteArray("\x35" "abc" "\x03\x00", 6), 11).isEmpty());
        QVERIFY(unpackLz4(QByteArray(2000, '\xFF'), 1000).isEmpty());

        QTemporaryDir dir;
        const QByteArray good = bg3Pak({{"Mods/A/meta.lsx", bg3Meta("A", "11111111-1111-1111-1111-111111111111")}});
        const QString path = dir.filePath("a.pak");
        QVERIFY(write(path, good));
        QCOMPARE(readBg3Pak(path).name, QString("A & co"));
        for (qsizetype size = 0; size < good.size(); size += 7) {
            QVERIFY(write(path, good.left(size)));
            readBg3Pak(path); // Only has to come back
        }
        for (qsizetype at = 0; at < good.size(); ++at) {
            QByteArray bad = good;
            bad[at] = char(0xFF);
            QVERIFY(write(path, bad));
            readBg3Pak(path);
        }
    }

    void sortingFollowsTheRulesAndKeepsWinners() {
        QTemporaryDir dir;
        const QByteArray text =
            "common:\n"
            "  - &shared\n"
            "    name: 'Shared.esp'\n"
            "  - &old\n"
            "    name: 'Old.esp'\n"
            "    condition: 'version(\"Old.esp\", \"2\", <)'\n"
            "groups:\n"
            "  - name: &early Fixes\n"
            "  - name: default\n"
            "    after: [ *early ]\n"
            "  - name: &late 'Player''s Start' # a comment\n"
            "    after:\n"
            "      - default\n"
            "plugins:\n"
            "  - name: 'Fix.esp'\n"
            "    group: *early\n"
            "  - name: '(\n"
            "      {0}Alt|\n"
            "      {0}Other)?Start\\.esp'\n"
            "    group: *late\n"
            "  - name: 'WeatherPatch.esp'\n"
            "    after:\n"
            "      - 'WeatherBase.esp'\n"
            "  - name: 'Clash.esp'\n"
            "    inc:\n"
            "      - *shared\n"
            "      - *old\n"
            "      - name: 'Fix.esp'\n"
            "        condition: 'version(\"Fix.esp\", \"2\", <)'\n"
            "    tag: [ Delev ]\n";
        const LootMasterlist rules = LoadOrder::parseLootMasterlist(text);
        QVERIFY(rules.valid);
        QVERIFY(rules.groupRank.value("fixes") < rules.groupRank.value("default") && rules.groupRank.value("default") < rules.groupRank.value("player's start"));
        for (const char *name : {"start.esp", "altstart.esp", "otherstart.esp"})
            QCOMPARE(rules.ruleFor(name).group, QString("player's start"));
        QCOMPARE(rules.ruleFor("restart.esp").group, QString());
        QCOMPARE(rules.ruleFor("clash.esp").incompatible, QStringList{"shared.esp"});
        QVERIFY(!LoadOrder::parseLootMasterlist("<html>Too many requests</html>").valid);

        GameEntry game = customGame(dir.filePath("Skyrim Special Edition"), "CreationEngine");
        game.nexusDomain = "skyrimspecialedition";
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.installPath + "/Data/Skyrim.esm", pluginFile({})));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &id, const QStringList &masters = {}, const QString &picture = {}) {
            ModEntry hint;
            hint.id = hint.name = id;
            return write(dir.filePath(id + "/" + id + ".esp"), pluginFile(masters)) && (picture.isEmpty() || write(dir.filePath(id + "/textures/" + picture), id.toUtf8()))
                   && deployer.installFromPath(game, "Default", dir.filePath(id), hint);
        };
        const auto sorted = [&] { return LoadOrder::sortProfileMods(game, *deployer.loadState(game.id).findProfile("Default"), rules); };
        QVERIFY(add("Start") && add("WeatherPatch") && add("WeatherBase") && add("Fix") && add("Needy", {"Skyrim.esm", "Last.esp"}) && add("Last"));
        QCOMPARE(sorted().orderedModIds, (QStringList{"Fix", "WeatherBase", "WeatherPatch", "Last", "Needy", "Start"}));
        QVERIFY(sorted().warnings.isEmpty());
        QVERIFY(add("Clash") && add("Shared"));
        QCOMPARE(sorted().warnings.size(), 1);

        // The player wants Fix's picture over Start's, so Fix stays below it in spite of the rules...
        QVERIFY(add("Start", {}, "sky.dds") && add("Fix", {}, "sky.dds"));
        QStringList order = sorted().orderedModIds;
        QVERIFY2(order.indexOf("Fix") > order.indexOf("Start"), qPrintable(order.join(' ')));
        QVERIFY(deployer.reorderProfileMods(game.id, "Default", order));
        QCOMPARE(sorted().movedCount, 0); // Sorting again changes nothing
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QCOMPARE(read(game.installPath + "/Data/textures/sky.dds"), QByteArray("Fix"));
        // ...unless the game can't load it there.
        QVERIFY(add("Start", {"Fix.esp"}, "sky.dds"));
        order = sorted().orderedModIds;
        QVERIFY2(order.indexOf("Fix") < order.indexOf("Start"), qPrintable(order.join(' ')));

        // Two that need each other can't both come first, but nothing gets lost.
        QVERIFY(add("Fix", {"Start.esp"}));
        order = sorted().orderedModIds;
        order.removeDuplicates();
        QCOMPARE(order.size(), 8);
    }

    void smallPluginsStayWhereTheyAre() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Skyrim Special Edition"), "CreationEngine");
        game.nexusDomain = "skyrimspecialedition";
        game.protonPrefix = dir.filePath("pfx");
        QVERIFY(write(game.installPath + "/Data/Skyrim.esm", pluginFile({})));
        QVERIFY(write(game.protonPrefix + "/user.reg", "WINE REGISTRY Version 2\n"));
        Deployer deployer(dir.filePath("data"));
        const auto add = [&](const QString &name, char flags, char moreFlags) {
            QByteArray plugin = pluginFile({"Skyrim.esm"});
            plugin[8] = flags;
            plugin[9] = moreFlags;
            return write(dir.filePath(name + "/" + name), plugin) && deployer.installFromPath(game, "Default", dir.filePath(name), {});
        };
        // The flag for small plugins (0x200) doesn't make one load earlier, but the one for masters does.
        QVERIFY(add("Big.esp", 0, 0) && add("Small.esp", 0, 2) && add("Master.esp", 1, 0) && add("Light.esl", 0, 0));
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        const QString folder = game.protonPrefix + "/drive_c/users/steamuser/AppData/Local/Skyrim Special Edition";
        QCOMPARE(QString(read(folder + "/Plugins.txt")).remove('\r').split('\n').filter("*"), (QStringList{"*Master.esp", "*Light.esl", "*Big.esp", "*Small.esp"}));
    }

    void sortingSaysWhenThereAreNoRules() {
        AppWindow app;
        QVERIFY(app.addGame("Skyrim Special Edition", "CreationEngine"));
        app.backend.selectGameById("custom-skyrim-special-edition");
        app.backend.updateGameSettings("", "skyrimspecialedition", "CreationEngine", "");
        for (const char *name : {"B.esp", "A.esp"})
            QVERIFY(write(app.dir.filePath(QString(name) + "/" + name), pluginFile(name[0] == 'B' ? QStringList{"A.esp"} : QStringList()))
                    && app.backend.installLocalMod(app.dir.filePath(name)));
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray answer = "<html>Sign in to this Wi-Fi</html>";
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                socket->readAll();
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
                socket->disconnectFromHost();
            });
        });
        app.backend.setLootBaseUrl("http://127.0.0.1:" + QString::number(server.serverPort()));
        app.backend.sortLoadOrder();
        QTRY_VERIFY2(app.backend.statusMessage().contains("couldn't be downloaded"), qPrintable(app.backend.statusMessage()));
        QCOMPARE(app.backend.mods().first().toMap().value("name").toString(), QString("A.esp"));
        // That answer wasn't kept, so the next try asks again.
        answer = "plugins:\n  - name: 'A.esp'\n    after: [ 'C.esp' ]\n";
        app.backend.sortLoadOrder();
        QTRY_COMPARE(app.backend.statusMessage(), QString("Load order is already sorted."));
        server.close();
        app.backend.sortLoadOrder(); // From now on there are rules from before
        QTRY_COMPARE(app.backend.statusMessage(), QString("Load order is already sorted."));
    }

    void appImagesPutThemselvesInTheMenu() {
        QTemporaryDir dir;
        const QString inside = dir.filePath("mount"), share = dir.filePath("share"), entry = share + "/applications/modbox.desktop";
        const QStringList names{"APPIMAGE", "APPDIR", "XDG_DATA_HOME", "PATH"};
        QHash<QString, QByteArray> before;
        for (const QString &name : names)
            before.insert(name, qgetenv(name.toLatin1()));
        const auto back = qScopeGuard([&] {
            for (const QString &name : names)
                before[name].isEmpty() ? qunsetenv(name.toLatin1()) : qputenv(name.toLatin1(), before[name]);
        });
        const QString source = QFileInfo(QString(__FILE__)).dir().filePath("../share/");
        const QString file = dir.filePath("My $Apps/Modbox 100%.AppImage");
        QVERIFY(write(inside + "/usr/bin/modbox", "x") && write(file, "x"));
        QVERIFY(QFile::setPermissions(inside + "/usr/bin/modbox", QFile::ReadOwner | QFile::ExeOwner));
        for (const char *name : {"modbox.desktop", "zz-modbox-nxm.desktop"})
            QVERIFY(write(inside + "/usr/share/applications/" + name, read(source + name)));
        QVERIFY(write(inside + "/usr/share/icons/hicolor/scalable/apps/modbox.svg", "<svg/>"));
        qputenv("XDG_DATA_HOME", share.toUtf8());
        qputenv("PATH", (inside + "/usr/bin").toUtf8());

        registerAppImage(); // Not an AppImage
        QVERIFY(!QFileInfo::exists(share));
        qputenv("APPIMAGE", file.toUtf8());
        qputenv("APPDIR", inside.toUtf8());
        registerAppImage();
        QVERIFY2(read(entry).contains("\nExec=\"" + dir.path().toUtf8() + "/My \\\\$Apps/Modbox 100%%.AppImage\" %u\n"), read(entry));
        QVERIFY(read(share + "/applications/zz-modbox-nxm.desktop").contains("100%%.AppImage"));
        QCOMPARE(read(share + "/icons/hicolor/scalable/apps/modbox.svg"), QByteArray("<svg/>"));

        // The file was moved. What somebody wrote themselves stays.
        QVERIFY(QFile::rename(file, dir.filePath("m.AppImage")));
        QVERIFY(write(share + "/applications/zz-modbox-nxm.desktop", "[Desktop Entry]\nMine\n"));
        qputenv("APPIMAGE", dir.filePath("m.AppImage").toUtf8());
        registerAppImage();
        QVERIFY(read(entry).contains("/m.AppImage\" %u"));
        QCOMPARE(read(share + "/applications/zz-modbox-nxm.desktop"), QByteArray("[Desktop Entry]\nMine\n"));
    }

    void unityModsThatReplaceGameFilesGoWhereThoseAre() {
        QTemporaryDir dir;
        const GameEntry game = customGame(dir.filePath("Plate"), "BepInEx");
        QVERIFY(write(game.installPath + "/PlateUp.exe", "MZ"));
        QVERIFY(write(game.installPath + "/UnityPlayer.dll", "PLAYER"));
        QVERIFY(write(game.installPath + "/PlateUp_Data/StreamingAssets/menu.png", "ORIGINAL"));
        QVERIFY(write(dir.filePath("mod/PlateUp_Data/StreamingAssets/menu.png"), "NEW"));
        QVERIFY(write(dir.filePath("mod/UnityPlayer.dll"), "PATCHED"));
        QVERIFY(write(dir.filePath("mod/plugins/Menu.dll"), "PLUGIN"));
        QVERIFY(write(dir.filePath("mod/Extra/notes.dll"), "EXTRA"));
        Deployer deployer(dir.filePath("data"));
        QString error;
        QVERIFY2(deployer.installFromPath(game, "Default", dir.filePath("mod"), {}, nullptr, &error), qPrintable(error));
        const auto before = folderContents(game.installPath);
        QVERIFY(deployer.deployProfile(game, "Default", false).ok);
        QCOMPARE(read(game.installPath + "/PlateUp_Data/StreamingAssets/menu.png"), QByteArray("NEW"));
        QCOMPARE(read(game.installPath + "/UnityPlayer.dll"), QByteArray("PATCHED"));
        QCOMPARE(read(game.installPath + "/BepInEx/plugins/Menu.dll"), QByteArray("PLUGIN"));
        QCOMPARE(read(game.installPath + "/BepInEx/plugins/mod/Extra/notes.dll"), QByteArray("EXTRA"));
        QVERIFY(deployer.undeploy(game, false).ok);
        QCOMPARE(folderContents(game.installPath), before);
    }

    void savesAreFoundWhereGamesKeepThem() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam"), pfx = dir.filePath("pfx"), user = pfx + "/drive_c/users/steamuser";
        // A Unity game under Proton: its maker and name are in app.info.
        GameEntry unity = customGame(dir.filePath("Plate"), "BepInEx");
        unity.source = "Steam";
        unity.appId = "1599600";
        unity.protonPrefix = pfx;
        QVERIFY(write(unity.installPath + "/PlateUp.exe", "MZ"));
        QVERIFY(write(unity.installPath + "/PlateUp_Data/app.info", "It's Happening\nPlateUp"));
        QVERIFY(write(user + "/AppData/LocalLow/It's Happening/PlateUp/Saves/slot1.plateupsave", "S1"));
        QVERIFY(write(user + "/AppData/LocalLow/It's Happening/PlateUp/Player.log", "log"));
        QVERIFY(write(steam + "/userdata/42/1599600/remote/cloud.dat", "C"));
        QList<SaveFolder> found = SaveGames::locate(unity, steam);
        QCOMPARE(found.size(), 2);
        QCOMPARE(found[0].key, QString("saves"));
        QVERIFY(found[0].path.endsWith("LocalLow/It's Happening/PlateUp"));
        QCOMPARE(found[1].key, QString("cloud"));

        // Fallout 4 keeps its saves in My Games; Balatro its mods next to its saves.
        GameEntry fallout = customGame(dir.filePath("Fallout 4"), "CreationEngine");
        fallout.appId = "377160";
        fallout.protonPrefix = pfx;
        QVERIFY(write(user + "/Documents/My Games/Fallout4/Saves/Save1.fos", "F"));
        found = SaveGames::locate(fallout, {});
        QCOMPARE(found.size(), 1);
        QVERIFY(found[0].path.endsWith("My Games/Fallout4/Saves"));

        // An Unreal game: its folder's name.
        GameEntry unreal = customGame(dir.filePath("Palworld"), "UnrealPak");
        unreal.protonPrefix = pfx;
        QVERIFY(QDir().mkpath(unreal.installPath + "/Pal/Content/Paks"));
        QVERIFY(write(user + "/AppData/Local/Pal/Saved/SaveGames/0/world.sav", "W"));
        found = SaveGames::locate(unreal, {});
        QCOMPARE(found.size(), 1);
        QVERIFY(found[0].path.endsWith("AppData/Local/Pal/Saved/SaveGames"));

        // A Linux Unity game keeps them in ~/.config/unity3d.
        const QByteArray configBefore = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        const auto restoreConfig = qScopeGuard([&] { configBefore.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", configBefore); });
        GameEntry native = customGame(dir.filePath("Native"), "BepInEx");
        QVERIFY(write(native.installPath + "/Native.x86_64", "\x7f" "ELF\x02"));
        QVERIFY(write(native.installPath + "/Native_Data/app.info", "Maker\nNative"));
        QVERIFY(write(dir.filePath("config/unity3d/Maker/Native/save.dat"), "N"));
        found = SaveGames::locate(native, {});
        QCOMPARE(found.size(), 1);
        QCOMPARE(found[0].path, dir.filePath("config/unity3d/Maker/Native"));
        // A maker that is a path is no folder name.
        QVERIFY(write(native.installPath + "/Native_Data/app.info", "../..\nNative"));
        QVERIFY(SaveGames::locate(native, {}).isEmpty());
    }

    void savesAreCopiedBeforePlayAndPutBack() {
        QTemporaryDir dir;
        const QString pfx = dir.filePath("pfx"), saves = pfx + "/drive_c/users/steamuser/AppData/Roaming/Balatro";
        GameEntry game = customGame(dir.filePath("Balatro"), "Lovely");
        game.appId = "2379780";
        game.protonPrefix = pfx;
        SaveGames vault(dir.filePath("data/saves"));
        SaveBackup made;
        QString error;
        QCOMPARE(vault.backUp(game, {}, "play", "Default", &made, &error), SaveGames::Result::NothingFound);

        QVERIFY(write(saves + "/1/save.jkr", "RUN 1"));
        QVERIFY(write(saves + "/1/profile.jkr", "PROFILE"));
        QVERIFY(write(saves + "/settings.jkr", "SET"));
        QVERIFY(write(saves + "/lovely/log/lovely.log", "LOG"));
        QVERIFY(write(dir.filePath("mods/Steamodded/main.lua"), "MOD"));
        QVERIFY(QFile::link(dir.filePath("mods"), saves + "/Mods")); // Balatro's mods are a link Modbox put there
        QCOMPARE(vault.backUp(game, {}, "play", "Default", &made, &error), SaveGames::Result::Made);
        QCOMPARE(made.files, 3);
        const QString first = made.id;
        QVERIFY(!QFileInfo::exists(vault.folder(game.id) + "/" + first + "/0/Mods"));
        QVERIFY(!QFileInfo::exists(vault.folder(game.id) + "/" + first + "/0/lovely"));
        // Nothing changed: no new copy.
        QCOMPARE(vault.backUp(game, {}, "play", "Default", &made, &error), SaveGames::Result::Unchanged);
        QCOMPARE(vault.list(game.id).size(), 1);

        // A mod breaks the run; the next copy shares the files that stayed the same.
        QTest::qWait(20);
        QVERIFY(write(saves + "/1/save.jkr", "BROKEN"));
        QVERIFY(write(saves + "/2/save.jkr", "NEW SLOT"));
        QCOMPARE(vault.backUp(game, {}, "play", "Default", &made, &error), SaveGames::Result::Made);
        const QString second = made.id;
        QVERIFY(second != first);
        struct stat a{}, b{};
        QVERIFY(::stat(QFile::encodeName(vault.folder(game.id) + "/" + first + "/0/1/profile.jkr").constData(), &a) == 0);
        QVERIFY(::stat(QFile::encodeName(vault.folder(game.id) + "/" + second + "/0/1/profile.jkr").constData(), &b) == 0);
        QCOMPARE(a.st_ino, b.st_ino);

        const auto contentsNow = [&] {
            auto all = folderContents(saves);
            all.remove("Mods");
            for (const QString &k : all.keys())
                if (k.startsWith("lovely"))
                    all.remove(k);
            return all;
        };
        QVERIFY(write(saves + "/2/save.jkr", "NEWER STILL"));
        QVERIFY2(vault.restore(game, {}, first, "Default", &error), qPrintable(error));
        QCOMPARE(read(saves + "/1/save.jkr"), QByteArray("RUN 1"));
        QVERIFY(!QFileInfo::exists(saves + "/2/save.jkr")); // Made after that copy
        QCOMPARE(read(dir.filePath("mods/Steamodded/main.lua")), QByteArray("MOD"));
        QVERIFY(QFileInfo(saves + "/Mods").isSymLink());
        QCOMPARE(read(saves + "/lovely/log/lovely.log"), QByteArray("LOG"));
        // What was there before is a copy of its own, so this can be undone.
        QCOMPARE(vault.list(game.id).first().reason, QString("restore"));
        const auto restored = contentsNow();
        QVERIFY2(vault.restore(game, {}, vault.list(game.id).first().id, "Default", &error), qPrintable(error));
        QCOMPARE(read(saves + "/2/save.jkr"), QByteArray("NEWER STILL"));
        QVERIFY2(vault.restore(game, {}, second, "Default", &error), qPrintable(error));
        QCOMPARE(read(saves + "/2/save.jkr"), QByteArray("NEW SLOT"));
        QVERIFY2(vault.restore(game, {}, first, "Default", &error), qPrintable(error));
        QCOMPARE(contentsNow(), restored);

        // A damaged list of files can't write outside the save folder.
        QFile manifest(vault.folder(game.id) + "/" + first + "/backup.json");
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        QByteArray json = manifest.readAll();
        manifest.close();
        json.replace("\"p\":\"settings.jkr\"", "\"p\":\"../../evil\"");
        QVERIFY(write(vault.folder(game.id) + "/" + first + "/backup.json", json));
        QVERIFY(!vault.restore(game, {}, first, "Default", &error));
        QVERIFY(!QFileInfo::exists(pfx + "/drive_c/users/evil"));
        QVERIFY(!vault.restore(game, {}, "../" + first, "Default", &error));
    }

    void puttingBackTheOldestSavesKeepsThatCopy() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Hades II"), "Generic");
        game.appId = "1145350";
        game.protonPrefix = dir.filePath("pfx");
        const QString saves = game.protonPrefix + "/drive_c/users/steamuser/Saved Games/Hades II";
        SaveGames vault(dir.filePath("data/saves"));
        const auto play = [&](const QByteArray &progress, const QString &reason = "play") {
            QTest::qWait(3);
            return write(saves + "/Profile1.sav", progress) && vault.backUp(game, {}, reason, "Default") == SaveGames::Result::Made;
        };
        for (int i = 1; i <= SaveGames::kKeep; ++i)
            QVERIFY(play("PLAY " + QByteArray::number(i)));
        QVERIFY(write(saves + "/Profile1.sav", "NOW"));
        const QString oldest = vault.list(game.id).last().id;
        QString error;
        QVERIFY2(vault.restore(game, {}, oldest, "Default", &error), qPrintable(error));
        QCOMPARE(read(saves + "/Profile1.sav"), QByteArray("PLAY 1"));
        const auto has = [&](const QString &id) {
            const QList<SaveBackup> all = vault.list(game.id);
            return std::any_of(all.cbegin(), all.cend(), [&](const SaveBackup &b) { return b.id == id; });
        };
        QVERIFY(has(oldest)); // It may be wanted again

        // A copy the player asked for doesn't go because the game was played often since.
        QVERIFY(play("BEFORE THE BOSS", "hand"));
        const QString byHand = vault.list(game.id).first().id;
        for (int i = 0; i < SaveGames::kKeep + 5; ++i)
            QVERIFY(play("LATER " + QByteArray::number(i)));
        QVERIFY(has(byHand));
        QCOMPARE(vault.list(game.id).size(), SaveGames::kKeep + 1);
    }

    void savesStayAsTheyAreWhenACopyCantBePutBack() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Hades II"), "Generic");
        game.appId = "1145350";
        game.protonPrefix = dir.filePath("pfx");
        const QString saves = game.protonPrefix + "/drive_c/users/steamuser/Saved Games/Hades II";
        SaveGames vault(dir.filePath("data/saves"));
        for (const char *name : {"a.sav", "b.sav", "c.sav"})
            QVERIFY(write(saves + "/" + name, "OLD"));
        SaveBackup old;
        QCOMPARE(vault.backUp(game, {}, "play", "Default", &old), SaveGames::Result::Made);
        QTest::qWait(3);
        for (const char *name : {"a.sav", "b.sav", "c.sav", "d.sav"})
            QVERIFY(write(saves + "/" + name, "NEWER"));
        const auto before = folderContents(saves);
        const QString unreadable = vault.folder(game.id) + "/" + old.id + "/0/c.sav";
        QVERIFY(QFile::setPermissions(unreadable, {}));
        QString error;
        QVERIFY(!vault.restore(game, {}, old.id, "Default", &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(folderContents(saves), before); // Not half old, half new
    }

    void savesGoBackToTheSteamAccountTheyCameFrom() {
        QTemporaryDir dir;
        const QString steam = dir.filePath("steam");
        const QString mine = steam + "/userdata/200/1145350/remote", theirs = steam + "/userdata/100/1145350/remote";
        GameEntry game = customGame(dir.filePath("Hades II"), "Generic");
        game.appId = "1145350";
        game.source = "Steam";
        SaveGames vault(dir.filePath("data/saves"));
        QVERIFY(write(mine + "/mine.sav", "MINE"));
        SaveBackup made;
        QString error;
        QCOMPARE(vault.backUp(game, steam, "play", "Default", &made, &error), SaveGames::Result::Made);

        // Someone else on this PC plays it too, and their account sorts first.
        QTest::qWait(3);
        QVERIFY(write(mine + "/mine.sav", "BROKEN"));
        QVERIFY(write(theirs + "/theirs.sav", "THEIRS"));
        QVERIFY2(vault.restore(game, steam, made.id, "Default", &error), qPrintable(error));
        QCOMPARE(read(mine + "/mine.sav"), QByteArray("MINE"));
        QCOMPARE(read(theirs + "/theirs.sav"), QByteArray("THEIRS"));
        QVERIFY(!QFileInfo::exists(theirs + "/mine.sav"));

        // With only the other account's saves left, there is nowhere to put these.
        QVERIFY(QDir(mine).removeRecursively());
        QVERIFY(!vault.restore(game, steam, made.id, "Default", &error));
        QCOMPARE(read(theirs + "/theirs.sav"), QByteArray("THEIRS"));
        QVERIFY(!QFileInfo::exists(theirs + "/mine.sav"));
    }

    void aRunningGameIsLeftAlone() {
        QTemporaryDir dir;
        const QString game = dir.filePath("game"), program = game + "/Game.x86_64";
        QVERIFY(write(game + "/hero.txt", "original"));
        QVERIFY(QFile::copy(QStandardPaths::findExecutable("bash"), program));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", "touch started-again"));
        for (const char *name : {"one", "two"}) {
            QVERIFY(write(dir.filePath(QString("mods/%1/%1.txt").arg(name)), name));
            QVERIFY(backend.installLocalMod(dir.filePath(QString("mods/%1").arg(name))));
        }
        QVERIFY(QFileInfo::exists(game + "/one.txt"));
        const auto idOf = [&](const QString &name) {
            for (const QVariant &v : backend.mods())
                if (v.toMap().value("name") == name)
                    return v.toMap().value("id").toString();
            return QString();
        };

        QProcess running;
        const auto quit = qScopeGuard([&] { running.kill(); running.waitForFinished(); });
        running.setWorkingDirectory(game);
        running.start(program, {"--norc", "-c", "read waiting"}); // Until it is closed
        QVERIFY(running.waitForStarted());

        // Nothing in its folder changes under it, but the pack does.
        backend.toggleMod(idOf("one"));
        QVERIFY(QFileInfo::exists(game + "/one.txt"));
        QVERIFY2(backend.statusMessage().contains("Alpha is running"), qPrintable(backend.statusMessage()));
        QVERIFY(!backend.mods().first().toMap().value("enabled").toBool() || !backend.mods().last().toMap().value("enabled").toBool());
        backend.removeMod(idOf("two"));
        QCOMPARE(read(game + "/two.txt"), QByteArray("two")); // Its file is still there to be read
        QVERIFY(write(dir.filePath("mods/three/three.txt"), "three"));
        QVERIFY(backend.installLocalMod(dir.filePath("mods/three")));
        QVERIFY(!QFileInfo::exists(game + "/three.txt"));
        backend.undeployCurrentGame();
        QVERIFY(QFileInfo::exists(game + "/one.txt"));
        QVERIFY(backend.statusError());
        backend.launchCurrentGame(); // Not a second time
        QTest::qWait(150);
        QVERIFY(!QFileInfo::exists(game + "/started-again"));
        const QString data = dir.filePath("data"), id = backend.selectedGameId();
        QCOMPARE(Cli::run({"modbox", "deploy", id}, paths, data), 1);
        QCOMPARE(Cli::run({"modbox", "undeploy", id}, paths, data), 1);
        QCOMPARE(Cli::run({"modbox", "launch", id}, paths, data), 1);
        // A switch that can't go into the game is no switch: the bar says it failed.
        QCOMPARE(Cli::run({"modbox", "switch", id, "Original", "--deploy"}, paths, data), 1);
        QCOMPARE(Deployer(data).loadState(id).activeProfile, QString("Default"));
        QVERIFY(QFileInfo::exists(game + "/one.txt"));

        // Once it is closed, everything goes in by itself.
        running.kill();
        QVERIFY(running.waitForFinished());
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(game + "/one.txt"), 8000);
        QTRY_VERIFY(!QFileInfo::exists(game + "/two.txt"));
        QTRY_COMPARE(read(game + "/three.txt"), QByteArray("three"));
        QCOMPARE(read(game + "/hero.txt"), QByteArray("original"));
    }

    void lookingIntoAGamesFolderIsNotPlayingIt() {
        GameEntry game;
        game.source = "Custom";
        game.installPath = "/games/Alpha";
        QVERIFY(!GameWatch::isGameProcess({"nvim", "/games/Alpha/BepInEx/config/a.cfg"}, game));
        QVERIFY(!GameWatch::isGameProcess({"/usr/bin/nautilus", "/games/Alpha/"}, game));
        QVERIFY(!GameWatch::isGameProcess({"tail", "-f", "/games/Alpha/BepInEx/LogOutput.log"}, game));
        QVERIFY(!GameWatch::isGameProcess({"/home/me/Modbox-x86_64.AppImage", "/games/Alpha/Alpha.exe"}, game));
        QVERIFY(GameWatch::isGameProcess({"wine", "/games/Alpha/Alpha.exe"}, game));
        QVERIFY(GameWatch::isGameProcess({"/bin/sh", "/games/Alpha/start.sh"}, game));
        QVERIFY(GameWatch::isGameProcess({"dotnet", "/games/Alpha/Alpha.dll"}, game));
        QVERIFY(GameWatch::isGameProcess({"/games/Alpha/Alpha"}, game));
    }

    void theWindowStaysAliveWhileAModIsAdded() {
        QTemporaryDir dir;
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        QVERIFY(write(dir.filePath("game/hero.txt"), "original"));
        QVERIFY(write(dir.filePath("mods/big/big.txt"), QByteArray(60 * 1024 * 1024, 'x')));
        QVERIFY(zip(dir.filePath("mods/big"), dir.filePath("big.zip")));
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("game"), "Generic", "", "alpha", ""));
        int ticks = 0;
        bool busy = false;
        QTimer timer; // Stands for the window's own redrawing
        connect(&timer, &QTimer::timeout, this, [&] { ++ticks; busy = busy || backend.busy(); });
        timer.start(5);
        QVERIFY2(backend.installLocalMod(dir.filePath("big.zip")), qPrintable(backend.statusMessage()));
        QVERIFY2(ticks > 2, qPrintable(QString("%1 ticks").arg(ticks)));
        QVERIFY(busy); // So the window can show that it works on something
        QVERIFY(!backend.busy());
        QVERIFY(QFileInfo::exists(dir.filePath("game/big.txt")));
    }

    void hugeCatalogsAreReadBesideTheWindow() {
        QTemporaryDir dir;
        QByteArray json = "[";
        const QByteArray filler(600, 'y');
        for (int i = 0; i < 20000; ++i) {
            json += (i ? "," : "") + QByteArray("{\"full_name\":\"A-Mod") + QByteArray::number(i) + "\",\"name\":\"Mod\",\"owner\":\"A\",\"versions\":[{\"version_number\":\"1.0.0\","
                    "\"download_url\":\"https://x/\",\"description\":\"" + filler + "\"}]}";
        }
        json += "]";
        QVERIFY(write(dir.filePath("thunderstore-demo.json"), json));
        StoreClient store(dir.path());
        int ticks = 0;
        qsizetype found = -1;
        QTimer timer;
        connect(&timer, &QTimer::timeout, this, [&] { ticks += found < 0; });
        connect(&store, &StoreClient::catalogReady, this, [&](const QString &, const QString &slug, const QList<StorePackage> &packages) {
            QCOMPARE(slug, QString("demo"));
            found = packages.size();
        });
        timer.start(2);
        store.fetchThunderstoreCatalog("demo", false);
        QTRY_COMPARE(found, qsizetype(20000));
        QVERIFY2(ticks > 2, qPrintable(QString("%1 ticks").arg(ticks)));
    }

    void catalogsAreReadTheSameHoweverTheyAreWritten() {
        const QByteArray one = "{\"full_name\":\"A-One\",\"name\":\"One\",\"versions\":[{\"version_number\":\"1.0.0\",\"download_url\":\"u\",\"description\":\"a \\\"}] [{ \\\\\"}]}";
        const QByteArray two = "{\"full_name\":\"A-Two\",\"name\":\"Two\",\"versions\":[{\"version_number\":\"2.0.0\",\"download_url\":\"u\",\"dependencies\":[\"A-One-1.0.0\"]}]}";
        const auto read = [](const QByteArray &json) { return names(StoreClient::parseThunderstoreCatalog(json)); };
        const QStringList both = {"A-One", "A-Two"};
        QCOMPARE(read("[" + one + "," + two + "]"), both);
        QCOMPARE(read(" \n[ " + one + " ,\r\n\t" + two + " ] \n"), both);
        QCOMPARE(StoreClient::parseThunderstoreCatalog("[" + one + "]").first().description, QString("a \"}] [{ \\"));
        QCOMPARE(read("[]"), QStringList());
        QCOMPARE(read(""), QStringList());
        QCOMPARE(read(one), QStringList());
        // Half a download is no catalog.
        QCOMPARE(read("[" + one + "," + two.chopped(5)), QStringList());
        QCOMPARE(read("[" + one + "," + two), QStringList());
        QCOMPARE(read("[" + one + ",{nonsense}]"), QStringList());
    }

    void nothingEndsAHuntWithModsLeftOff() {
        QTemporaryDir dir;
        const QString game = dir.filePath("game");
        QVERIFY(write(game + "/hero.txt", "original"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", ""));
        const auto add = [&](const QString &name) {
            return write(dir.filePath("mods/" + name + "/" + name + ".txt"), "x") && backend.installLocalMod(dir.filePath("mods/" + name));
        };
        for (const char *name : {"a", "b", "c", "d"})
            QVERIFY(add(name));
        const auto onNames = [&] {
            QStringList on;
            for (const QVariant &v : backend.mods())
                if (v.toMap().value("enabled").toBool())
                    on << v.toMap().value("name").toString();
            on.sort();
            return on;
        };

        // The one it found is removed instead of turned off: a natural thing to do.
        backend.startHunt();
        while (backend.hunt().value("found").toString().isEmpty())
            backend.huntAnswer(true);
        const QString found = backend.hunt().value("found").toString();
        QCOMPARE(onNames(), QStringList{found});
        backend.removeMod(backend.hunt().value("foundId").toString());
        QStringList rest = {"a", "b", "c", "d"};
        rest.removeAll(found);
        QCOMPARE(onNames(), rest);
        for (const QString &name : rest)
            QVERIFY2(QFileInfo::exists(game + "/" + name + ".txt"), qPrintable(name));
        QVERIFY(!backend.hunt().value("running").toBool());

        // A mod added in the middle stays on, and the button of another mod can't turn on more than the test has.
        backend.startHunt();
        QVERIFY(add("new"));
        const QStringList testing = onNames();
        for (const QVariant &v : backend.mods())
            if (!v.toMap().value("enabled").toBool())
                backend.enableMods({v.toMap().value("id").toString()});
        QCOMPARE(onNames(), testing);
        backend.huntAnswer(false);
        QVERIFY(onNames().contains("new"));
        backend.finishHunt(false);
        QCOMPARE(onNames(), rest + QStringList{"new"});

        // Looking in another pack doesn't forget the first search.
        backend.startHunt();
        QVERIFY(backend.createProfile("Second", false));
        QVERIFY(add("e") && add("f"));
        backend.startHunt();
        QVERIFY(backend.statusError());
        QCOMPARE(onNames(), QStringList({"e", "f"}));
        backend.finishHunt(false);
        backend.selectProfile("Default");
        QCOMPARE(onNames(), rest + QStringList{"new"});

        // Nor does another name for the pack.
        backend.selectProfile("Second");
        backend.startHunt();
        QCOMPARE(onNames().size(), 1);
        QVERIFY2(backend.renameProfile("Second", "Third"), qPrintable(backend.statusMessage()));
        QVERIFY(backend.hunt().value("running").toBool());
        backend.finishHunt(false);
        QCOMPARE(onNames(), QStringList({"e", "f"}));
    }

    void aDamagedListOfPacksIsNeverReplacedByAnEmptyOne() {
        QTemporaryDir dir;
        const GameEntry game = customGame(dir.filePath("game"), "Generic");
        QVERIFY(write(game.installPath + "/hero.txt", "original"));
        const Deployer deployer(dir.filePath("data"));
        const QString file = dir.filePath("data/state/" + game.id + ".json");
        const auto mods = [&](const Deployer &d) {
            QStringList out;
            const GameModState state = d.loadState(game.id);
            for (const ModEntry &m : state.findProfile("Default")->mods)
                out << m.name;
            return out;
        };
        for (const char *name : {"one", "two"}) {
            QVERIFY(write(dir.filePath(QString("mods/%1/%1.txt").arg(name)), name));
            QVERIFY(deployer.installFromPath(game, "Default", dir.filePath(QString("mods/%1").arg(name)), ModEntry{}));
        }
        QVERIFY(deployer.deployProfile(game, "Default").ok);

        // A PC that lost power can leave an empty file, a full disk half of one.
        for (const QByteArray &damaged : {QByteArray(), read(file).left(100)}) {
            QVERIFY(write(file, damaged));
            QCOMPARE(mods(deployer), QStringList({"one", "two"}));
            QString error;
            QVERIFY2(deployer.createProfile(game.id, "Extra" + QString::number(damaged.size()), {}, &error), qPrintable(error));
            QCOMPARE(mods(deployer), QStringList({"one", "two"}));
            QVERIFY(QJsonDocument::fromJson(read(file)).isObject());
        }
        QVERIFY(deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(game.installPath + "/one.txt"), QByteArray("one"));

        // With nothing left to read, nothing is changed: not the file, not the game.
        for (const QFileInfo &f : QDir(dir.filePath("data/state")).entryInfoList(QDir::Files))
            QVERIFY(write(f.filePath(), "{ \"half"));
        QString error;
        QVERIFY(!deployer.createProfile(game.id, "More", {}, &error));
        QVERIFY2(error.contains(file), qPrintable(error));
        QVERIFY(!deployer.deployProfile(game, "Default").ok);
        QCOMPARE(read(file), QByteArray("{ \"half"));
        QCOMPARE(read(game.installPath + "/one.txt"), QByteArray("one"));
        QVERIFY(deployer.undeploy(game).ok); // The original game doesn't need that list
        QVERIFY(!QFileInfo::exists(game.installPath + "/one.txt"));
        QCOMPARE(read(game.installPath + "/hero.txt"), QByteArray("original"));
        QCOMPARE(read(file), QByteArray("{ \"half"));
        QVERIFY(QFile::remove(file)); // Starting over is the player's choice
        QVERIFY(mods(deployer).isEmpty());
        QVERIFY(deployer.createProfile(game.id, "More", {}, &error));
    }

    void aDamagedGameListIsNotReplaced() {
        QTemporaryDir dir;
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        QVERIFY(QDir().mkpath(dir.filePath("Alpha")) && QDir().mkpath(dir.filePath("Beta")));
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", dir.filePath("Alpha"), "Generic", "", "", ""));
        const QByteArray half = read(paths.customGamesJson).chopped(10);
        QVERIFY(write(paths.customGamesJson, half));
        QVERIFY(!backend.addCustomGame("Beta", dir.filePath("Beta"), "Generic", "", "", ""));
        QVERIFY2(backend.statusMessage().contains(paths.customGamesJson), qPrintable(backend.statusMessage()));
        QCOMPARE(read(paths.customGamesJson), half);
    }

    void oldSaveCopiesGoButEachPacksNewestStays() {
        QTemporaryDir dir;
        GameEntry game = customGame(dir.filePath("Hades II"), "Generic");
        game.appId = "1145350";
        game.protonPrefix = dir.filePath("pfx");
        const QString saves = game.protonPrefix + "/drive_c/users/steamuser/Saved Games/Hades II";
        SaveGames vault(dir.filePath("data/saves"));
        QVERIFY(write(saves + "/Profile1.sav", "0"));
        QCOMPARE(vault.backUp(game, {}, "play", "Rare", nullptr, nullptr), SaveGames::Result::Made);
        for (int i = 1; i <= SaveGames::kKeep + 3; ++i) {
            QVERIFY(write(saves + "/Profile1.sav", QByteArray::number(i)));
            QFile f(saves + "/Profile1.sav");
            QVERIFY(f.open(QIODevice::ReadWrite) && f.setFileTime(QDateTime::currentDateTime().addSecs(i), QFileDevice::FileModificationTime));
            f.close();
            QCOMPARE(vault.backUp(game, {}, "play", "Default", nullptr, nullptr), SaveGames::Result::Made);
        }
        const QList<SaveBackup> left = vault.list(game.id);
        QCOMPARE(left.size(), SaveGames::kKeep + 1);
        QCOMPARE(left.last().pack, QString("Rare"));
        QString error;
        QVERIFY2(vault.restore(game, {}, left.last().id, "Default", &error), qPrintable(error));
        QCOMPARE(read(saves + "/Profile1.sav"), QByteArray("0"));
    }

    void huntFindsTheBrokenModWithWhatItNeeds() {
        // Every mod in every place, with mods that need others: the one found is the one that breaks
        // it, every test has what its mods need, and it takes no more tries than halving would.
        QRandomGenerator rng(7);
        for (int n = 2; n <= 13; ++n) {
            for (int round = 0; round < 6; ++round) {
                ProfileEntry pack;
                pack.name = "Default";
                for (int i = 0; i < n; ++i) {
                    ModEntry m;
                    m.id = QString("Maker-Mod%1").arg(i);
                    m.name = QString("Mod %1").arg(i);
                    m.priority = n - i; // Load order is not the order they need each other in
                    if (i > 0 && rng.bounded(3) == 0)
                        m.dependencies << QString("Maker-Mod%1-1.0.0").arg(rng.bounded(i));
                    pack.mods << m;
                }
                if (round % 2) { // With a loader
                    pack.mods[n - 1].id = "BepInEx-BepInExPack";
                    pack.mods[n - 1].dependencies.clear();
                }
                ModEntry off; // Off from the start: never turned on
                off.id = "Maker-Off";
                off.enabled = false;
                pack.mods << off;
                for (int culprit = 0; culprit < n; ++culprit) {
                    ModHunt hunt = ModHunt::start("g", pack);
                    QVERIFY(hunt.running());
                    QCOMPARE(hunt.original.size(), n);
                    const QString bad = pack.mods[culprit].id;
                    int tries = 0;
                    while (hunt.found().isEmpty()) {
                        const QStringList on = hunt.onNow();
                        QVERIFY(!on.contains("Maker-Off"));
                        for (const ModEntry &m : pack.mods) {
                            if (!on.contains(m.id))
                                continue;
                            for (const ModEntry &dep : pack.mods) {
                                if (m.needs(dep) || (ModHunt::isBase(dep) && !ModHunt::isBase(m)))
                                    QVERIFY2(on.contains(dep.id), qPrintable(m.id + " without " + dep.id));
                            }
                        }
                        hunt.answer(on.contains(bad));
                        QVERIFY(++tries <= 5);
                    }
                    QCOMPARE(hunt.found(), bad);
                    QVERIFY2(tries <= int(std::ceil(std::log2(double(n)))), qPrintable(QString("%1 tries for %2").arg(tries).arg(n)));
                    QCOMPARE(ModHunt::fromJson(hunt.toJson()).found(), bad);
                }
            }
        }
        ProfileEntry one;
        ModEntry m;
        m.id = "Only";
        one.mods << m;
        QVERIFY(!ModHunt::start("g", one).running());
    }

    void huntTurnsModsOffAndPutsThemBack() {
        QTemporaryDir dir;
        const QString game = dir.filePath("game");
        QVERIFY(write(game + "/hero.txt", "original"));
        DiscoveryPaths paths;
        paths.customGamesJson = dir.filePath("custom.json");
        Backend backend(paths, dir.filePath("data"), true);
        QVERIFY(backend.addCustomGame("Alpha", game, "Generic", "", "alpha", ""));
        for (const char *name : {"a", "b", "c", "d", "e"}) {
            QVERIFY(write(dir.filePath(QString("mods/%1/%1.txt").arg(name)), name));
            backend.installLocalMod(dir.filePath(QString("mods/%1").arg(name)));
        }
        const auto onNames = [&] {
            QStringList on;
            for (const QVariant &v : backend.mods())
                if (v.toMap().value("enabled").toBool())
                    on << v.toMap().value("name").toString();
            on.sort();
            return on;
        };
        backend.toggleMod(backend.mods().last().toMap().value("id").toString()); // e stays off
        QCOMPARE(onNames(), QStringList({"a", "b", "c", "d"}));
        backend.startHunt();
        QVERIFY2(!backend.statusError(), qPrintable(backend.statusMessage()));
        QVariantMap hunt = backend.hunt();
        QVERIFY(hunt.value("running").toBool());
        QCOMPARE(hunt.value("onCount").toInt(), 2);
        QCOMPARE(onNames().size(), 2);
        QVERIFY(QFileInfo::exists(game + "/" + onNames().first() + ".txt"));

        // Modbox is closed and opened again in the middle of it.
        const QStringList firstTest = onNames();
        {
            Backend again(paths, dir.filePath("data"), true);
            again.selectGameById(backend.selectedGameId());
            QCOMPARE(again.hunt().value("test").toInt(), 1);
            again.huntAnswer(true); // c is the broken one: in the first half
        }
        backend.selectGameById(backend.selectedGameId());
        backend.rescanGames();
        hunt = backend.hunt();
        QCOMPARE(hunt.value("test").toInt(), 2);
        QCOMPARE(onNames().size(), 1);
        backend.huntAnswer(!onNames().contains(firstTest.last()) ? false : true);
        hunt = backend.hunt();
        QVERIFY(!hunt.value("found").toString().isEmpty());
        const QString found = hunt.value("found").toString();
        QVERIFY(firstTest.contains(found));

        backend.finishHunt(true);
        QVERIFY(!backend.hunt().value("running").toBool());
        QStringList expected = {"a", "b", "c", "d"};
        expected.removeAll(found);
        QCOMPARE(onNames(), expected);
        QVERIFY(!QFileInfo::exists(game + "/" + found + ".txt"));
        QVERIFY(!QFileInfo::exists(game + "/e.txt"));
        QVERIFY(QDir(dir.filePath("data/hunts")).isEmpty());

        // Stopping halfway puts everything back, and until then the search alone turns mods on and off.
        backend.startHunt();
        const QStringList testing = onNames();
        backend.toggleMod(expected.first());
        QCOMPARE(onNames(), testing);
        QVERIFY(backend.statusError());
        backend.huntAnswer(false);
        backend.finishHunt(false);
        QCOMPARE(onNames(), expected);
    }

    void quickExitsAreNoticedAndTheLogIsRead() {
        GameEntry game;
        game.source = "Steam";
        game.appId = "1623730";
        game.installPath = "/games/common/Palworld";
        QVERIFY(GameWatch::isGameProcess({"/steam/reaper", "SteamLaunch", "AppId=1623730", "--", "x"}, game));
        QVERIFY(!GameWatch::isGameProcess({"/steam/reaper", "SteamLaunch", "AppId=16237300"}, game));
        QVERIFY(GameWatch::isGameProcess({"Z:\\games\\common\\Palworld\\Pal\\Binaries\\Win64\\Palworld-Win64-Shipping.exe"}, game));
        QVERIFY(GameWatch::isGameProcess({"/games/common/Palworld/Palworld.exe"}, game));
        QVERIFY(!GameWatch::isGameProcess({"/games/common/PalworldTwo/x.exe"}, game));
        QVERIFY(!GameWatch::isGameProcess({"/usr/bin/modbox", "/games/common/Palworld/x"}, game));

        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("proc/100/cmdline"), QByteArray("/steam/reaper\0SteamLaunch\0AppId=1623730\0", 41)));
        QVERIFY(write(dir.filePath("proc/101/cmdline"), QByteArray("bash\0", 5)));
        QVERIFY(GameWatch::anyRunning(game, dir.filePath("proc")));
        QVERIFY(QFile::remove(dir.filePath("proc/100/cmdline")));
        QVERIFY(!GameWatch::anyRunning(game, dir.filePath("proc")));

        ModEntry loader, more, quiet;
        loader.id = "BepInEx-BepInExPack";
        loader.name = "BepInExPack";
        more.id = "Maker-MoreSlots";
        more.name = "MoreSlots";
        quiet.id = "Maker-Quiet";
        quiet.name = "Quiet";
        const QList<ModEntry> mods = {loader, more, quiet};
        QVariantMap hints = GameWatch::blame("[Info   : BepInEx] Loading 2 plugins\n"
                                             "[Error  : BepInEx] Error loading [MoreSlots 1.2.0]: System.TypeLoadException\n"
                                             "[Info   : Quiet] ready", mods);
        QCOMPARE(hints.value("blamedName").toString(), QString("MoreSlots"));
        QVERIFY(hints.value("line").toString().contains("TypeLoadException"));
        hints = GameWatch::blame("[Info] Loaded with 0 errors\n[Message] fine", mods);
        QVERIFY(hints.isEmpty());
        // Unity names the file a mod put in place of the game's own.
        ModEntry patch;
        patch.id = "BrokenPatch";
        patch.name = "Broken Patch";
        patch.files = {"PlateUp_Data/Managed/UnityEngine.CoreModule.dll"};
        hints = GameWatch::blame("  ERROR: SymGetSymFromAddr64, GetLastError: 'Success.'\n"
                                 "Failed loading assembly Managed/UnityEngine.CoreModule.dll reason: File does not contain a valid CIL image\n"
                                 "Crash!!!", {loader, more, patch});
        QCOMPARE(hints.value("blamedId").toString(), QString("BrokenPatch"));
        hints = GameWatch::blame("Unhandled exception in the game itself", mods);
        QVERIFY(hints.value("blamedId").toString().isEmpty());
        QVERIFY(!hints.value("line").toString().isEmpty());
    }

    void collectionLinksAreRead() {
        const auto parts = [](const QString &text, const QString &domain = {}) {
            const NexusCollectionRef ref = NexusCollection::parseUrl(text, domain);
            return ref.valid ? ref.domain + " " + ref.slug + " " + QString::number(ref.revision) : QString();
        };
        QCOMPARE(parts("https://next.nexusmods.com/skyrimspecialedition/collections/ab12cd"), QString("skyrimspecialedition ab12cd 0"));
        QCOMPARE(parts("https://www.nexusmods.com/games/fallout4/collections/xy99zz/revisions/7"), QString("fallout4 xy99zz 7"));
        QCOMPARE(parts("nxm://stardewvalley/collections/tckf0m/revisions/12"), QString("stardewvalley tckf0m 12"));
        QCOMPARE(parts("ab12cd", "fallout4"), QString("fallout4 ab12cd 0"));
        for (const char *bad : {"https://evil.example.com/skyrim/collections/ab12cd", "nxm://skyrim/mods/1/files/2", "ab12cd", "https://www.nexusmods.com/skyrim/mods/5",
                                "https://www.nexusmods.com/a%22b/collections/ab12cd", "file:///nexusmods.com/x/collections/ab12cd"})
            QVERIFY2(parts(bad).isEmpty(), bad);
    }

    void collectionsComeInOneByOne() {
        AppWindow app;
        QVERIFY(app.addGame("ColGame", "BepInEx"));
        const QString folder = app.dir.filePath("ColGame");
        app.backend.selectGameById("custom-colgame");
        app.backend.updateGameSettings("", "skyrimspecialedition", "BepInEx", "");
        QVERIFY(app.show());
        QHash<QByteArray, QByteArray> files;
        for (const char *name : {"Alpha", "Beta", "Extra"}) {
            QVERIFY(write(app.dir.filePath(QString(name) + "/plugins/" + name + ".dll"), name));
            QCOMPARE(QProcess::execute("bsdtar", {"-a", "-cf", app.dir.filePath(QString(name) + ".zip"), "-C", app.dir.filePath(name), "."}), 0);
            files.insert(name, read(app.dir.filePath(QString(name) + ".zip")));
        }
        const QByteArray info =
            "{\"data\":{\"collection\":{\"name\":\"Essentials & More\",\"latestPublishedRevision\":{\"totalSize\":\"2048000\",\"externalResources\":["
            "{\"name\":\"Own settings\",\"resourceType\":\"bundle\",\"resourceUrl\":null,\"optional\":false},"
            "{\"name\":\"Elsewhere\",\"resourceType\":\"browse\",\"resourceUrl\":\"https://example.com/mod\",\"optional\":false},"
            "{\"name\":\"Odd\",\"resourceType\":\"browse\",\"resourceUrl\":\"file:///etc/passwd\",\"optional\":false}],\"modFiles\":["
            "{\"optional\":false,\"fileId\":1001,\"file\":{\"name\":\"Main File\",\"version\":\"1.0\",\"mod\":{\"modId\":10,\"name\":\"Alpha\",\"author\":\"A\",\"game\":{\"domainName\":\"skyrimspecialedition\"}}}},"
            "{\"optional\":false,\"fileId\":1002,\"file\":{\"name\":\"Beta\",\"version\":\"1.2\",\"mod\":{\"modId\":20,\"name\":\"Beta\",\"author\":\"B\"}}},"
            "{\"optional\":false,\"fileId\":1004,\"file\":{\"name\":\"Broken\",\"version\":\"1\",\"mod\":{\"modId\":40,\"name\":\"Broken\",\"author\":\"B\"}}},"
            "{\"optional\":true,\"fileId\":1003,\"file\":{\"name\":\"Extra\",\"version\":\"2.0\",\"mod\":{\"modId\":30,\"name\":\"Extra\",\"author\":\"C\"}}}]}}}}";
        bool isPaid = false;
        QStringList asked;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QByteArray url = "http://127.0.0.1:" + QByteArray::number(server.serverPort());
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                const QByteArray path = socket->readAll().split(' ').value(1);
                asked << path;
                QByteArray status = "200 OK", body;
                const QHash<QByteArray, QByteArray> mods{{"10/files/1001", "Alpha"}, {"20/files/1002", "Beta"}, {"30/files/1003", "Extra"}};
                const QByteArray file = mods.value(path.mid(path.indexOf("/mods/") + 6).split('?').first().replace("/download_link.json", ""));
                if (path.startsWith("/v2/graphql"))
                    body = info;
                else if (path.startsWith("/dl/"))
                    body = files.value(path.mid(4).chopped(4));
                else if (path.contains("/files/1004/"))
                    status = "404 Not Found";
                else if (path.contains("download_link.json") && !isPaid && !path.contains("key=k"))
                    status = "403 Forbidden";
                else if (path.contains("download_link.json"))
                    body = "[{\"URI\":\"" + url + "/dl/" + file + ".zip\"}]";
                socket->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        app.backend.setNexusUrl(url);
        OpenedPages pages;

        // Its button on Nexus opens the window, and looking needs no account.
        QObject *dialog = app.dialog("collectionDialog");
        app.backend.handleNxmLink("nxm://skyrimspecialedition/collections/ab12cd/revisions/0");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(app.backend.nexusCollection().value("valid").toBool());
        const QVariantMap shown = app.backend.nexusCollection();
        QCOMPARE(shown.value("name").toString(), QString("Essentials & More"));
        QCOMPARE(shown.value("requiredCount").toInt(), 4);
        QCOMPARE(shown.value("optionalCount").toInt(), 1);
        QCOMPARE(shown.value("notIncluded").toStringList(), (QStringList{"Own settings", "Odd"}));
        QCOMPARE(shown.value("files").toList().first().toMap().value("name").toString(), QString("Alpha (Main File)"));
        app.backend.installNexusCollection();
        QVERIFY(app.backend.statusMessage().contains("Nexus Mods key"));
        QCOMPARE(app.backend.activeProfile(), QString("Default"));

        // A free account: every file takes a click on its page.
        app.backend.setNexusApiKey("test-key");
        app.backend.installNexusCollection();
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QCOMPARE(app.backend.activeProfile(), QString("Essentials & More"));
        QTRY_COMPARE(pages.urls.size(), 1);
        QVERIFY2(pages.urls.first().contains("/mods/10?tab=files&file_id=1001&nmm=1"), qPrintable(pages.urls.first()));
        QVERIFY(app.backend.collection().value("running").toBool() && !app.backend.busy());
        QQuickItem *card = app.find("collectionCard");
        QVERIFY(card && card->isVisible());
        app.backend.handleNxmLink("nxm://skyrimspecialedition/mods/10/files/1001?key=k&expires=9");
        QVERIFY(app.backend.pendingLink().isEmpty()); // It is on the list, so there is nothing to ask
        QTRY_COMPARE(pages.urls.size(), 2);           // And on to the next one
        QCOMPARE(app.backend.collection().value("left").toInt(), 3);
        QCOMPARE(app.backend.mods().size(), 1);
        QVERIFY(!QFileInfo::exists(folder + "/BepInEx/plugins/Alpha.dll")); // Goes in with the rest

        // Something else from Nexus still asks.
        app.backend.handleNxmLink("nxm://skyrimspecialedition/mods/30/files/1003?key=k&expires=9");
        QTRY_VERIFY(!app.backend.pendingLink().isEmpty());
        app.backend.dismissLink();

        // Pausing puts what came so far into the game. The list is still there after a restart.
        app.backend.pauseCollection();
        QCOMPARE(read(folder + "/BepInEx/plugins/Alpha.dll"), QByteArray("Alpha"));
        QVERIFY(!app.backend.collection().value("running").toBool());
        {
            const Deployer deployer(app.dir.filePath("data"));
            const ProfileEntry pack = *deployer.loadState("custom-colgame").findProfile("Essentials & More");
            QCOMPARE(pack.wanted.size(), 3);
            QCOMPARE(pack.wanted.first().key(), QString("nexus-skyrimspecialedition-20-1002"));
        }

        // A paid one gets them without a click, up to a file that Nexus no longer has.
        isPaid = true;
        app.backend.continueCollection();
        QTRY_VERIFY(!app.backend.collection().value("running").toBool());
        QVERIFY2(app.backend.statusMessage().contains("Broken"), qPrintable(app.backend.statusMessage()));
        QCOMPARE(read(folder + "/BepInEx/plugins/Beta.dll"), QByteArray("Beta"));
        QCOMPARE(app.backend.collection().value("next").toString(), QString("Broken"));
        QCOMPARE(pages.urls.size(), 2);
        app.backend.skipCollectionFile();
        QCOMPARE(app.backend.collection().value("next").toString(), QString("Elsewhere"));
        QVERIFY(app.backend.collection().value("elsewhere").toBool());
        app.backend.continueCollection();
        QCOMPARE(pages.urls.last(), QString("https://example.com/mod"));
        QVERIFY(app.backend.collection().isEmpty() && !card->isVisible() && !app.backend.busy());

        // Again with the optional one. Another pack of that name gets a number.
        app.backend.fetchNexusCollection("ab12cd");
        QTRY_VERIFY(app.backend.nexusCollection().value("valid").toBool());
        app.backend.installNexusCollection(true);
        QCOMPARE(app.backend.activeProfile(), QString("Essentials & More (2)"));
        QTRY_VERIFY(!app.backend.collection().value("running").toBool());
        app.backend.skipCollectionFile();
        app.backend.continueCollection();
        QTRY_VERIFY(!app.backend.collection().value("running").toBool());
        QCOMPARE(app.backend.mods().size(), 3);
        QVERIFY2(app.backend.statusMessage().contains("isn't on Nexus Mods"), qPrintable(app.backend.statusMessage()));
        QCOMPARE(pages.urls.size(), 3); // That page only opens after a click
        app.backend.forgetCollection();
        QVERIFY(app.backend.collection().isEmpty());

        // Two pages open at once: the second link waits for the first.
        isPaid = false;
        app.backend.fetchNexusCollection("ab12cd");
        QTRY_VERIFY(app.backend.nexusCollection().value("valid").toBool());
        app.backend.installNexusCollection();
        QTRY_COMPARE(pages.urls.size(), 4);
        app.backend.handleNxmLink("nxm://skyrimspecialedition/mods/10/files/1001?key=k&expires=9");
        QVERIFY(app.backend.busy());
        app.backend.handleNxmLink("nxm://skyrimspecialedition/mods/20/files/1002?key=k&expires=9");
        QTRY_COMPARE(app.backend.mods().size(), 2);
        QTRY_VERIFY(!app.backend.collection().value("running").toBool());
        QCOMPARE(pages.urls.size(), 4);

        // For another game.
        app.backend.updateGameSettings("", "fallout4", "BepInEx", "");
        app.backend.fetchNexusCollection("https://www.nexusmods.com/skyrimspecialedition/collections/ab12cd");
        QTRY_VERIFY(app.backend.nexusCollection().value("valid").toBool());
        QVERIFY(app.backend.nexusCollection().contains("wrongGame"));
        app.backend.installNexusCollection();
        QCOMPARE(app.backend.activeProfile(), QString("Essentials & More (3)"));
        QVERIFY2(app.warnings.isEmpty(), qPrintable(app.warnings.join('\n')));
    }

    void anIdCannotLeaveItsFolder() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = dir.path();
        const Deployer deployer(root);
        const QString outside = QDir::cleanPath(root + "/../pwned.json");

        QVERIFY2(deployer.stateFilePath("../../pwned").isEmpty(), qPrintable(deployer.stateFilePath("../../pwned")));
        QVERIFY(deployer.stagingRoot("../pwned").isEmpty());
        QVERIFY(deployer.backupRoot("a/b").isEmpty());
        QVERIFY(deployer.deploymentRecordPath("ok/../../pwned").isEmpty());
        QCOMPARE(deployer.stateFilePath("plateup"), QDir::cleanPath(root + "/state/plateup.json"));
        QCOMPARE(deployer.stagingRoot("plateup"), QDir::cleanPath(root + "/staging/plateup"));

        QVERIFY(LoadOrder::cachedMasterlistPath(root, "../loot").isEmpty());
        QCOMPARE(LoadOrder::cachedMasterlistPath(root, "skyrimse"), QDir::cleanPath(root + "/cache/loot-skyrimse.yaml"));

        GameEntry game;
        game.id = "../pwned";
        const ProtonReport hostile = ProtonBridge::inspect(game, ProfileEntry{}, root);
        QVERIFY2(hostile.wrapperScriptPath.isEmpty(), qPrintable(hostile.wrapperScriptPath));
        game.id = "plateup";
        QCOMPARE(ProtonBridge::inspect(game, ProfileEntry{}, root).wrapperScriptPath,
                 QDir::cleanPath(root + "/launchers/plateup-launch.sh"));

        GameModState state;
        state.gameId = "../../pwned";
        QString error;
        QVERIFY(!deployer.saveState(state, &error));
        QVERIFY2(!QFileInfo::exists(outside), qPrintable(outside));
    }

    void aLutrisSlugCannotRunShellCommands() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath("game");
        QVERIFY(QDir().mkpath(folder));
        int connections = 0;
        const auto fill = [&](const QString &path, const QString &create, const QString &insert) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath()))
                return false;
            const QString conn = QStringLiteral("lutris-setup-%1").arg(++connections);
            bool ok = false;
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
                db.setDatabaseName(path);
                if (db.open()) {
                    QSqlQuery q(db);
                    ok = q.exec(create);
                    for (const QString &slug : {QStringLiteral("fallout-new-vegas"), QStringLiteral("ok; touch pwned")}) {
                        const QString title = slug.contains(';') ? QStringLiteral("Hostile") : QStringLiteral("Safe");
                        q.prepare(insert);
                        q.addBindValue(slug);
                        q.addBindValue(title);
                        q.addBindValue(folder);
                        ok = ok && q.exec();
                    }
                }
                db.close();
            }
            QSqlDatabase::removeDatabase(conn);
            return ok;
        };
        const QString lutrisDb = dir.filePath("pga.db");
        const QString flatpakDb = dir.filePath("home/.var/app/net.lutris.Lutris/data/pga.db");
        const QString omakadeDb = dir.filePath("omakade.sqlite3");
        QVERIFY(fill(lutrisDb, "CREATE TABLE games (slug TEXT, name TEXT, directory TEXT, runner TEXT, configpath TEXT, installed INTEGER)",
                     "INSERT INTO games (slug, name, directory, runner, configpath, installed) VALUES (?, ?, ?, 'linux', '', 1)"));
        QVERIFY(fill(flatpakDb, "CREATE TABLE games (slug TEXT, name TEXT, directory TEXT, runner TEXT, configpath TEXT, installed INTEGER)",
                     "INSERT INTO games (slug, name, directory, runner, configpath, installed) VALUES (?, ?, ?, 'linux', '', 1)"));
        QVERIFY(fill(omakadeDb, "CREATE TABLE lutris_games (slug TEXT, name TEXT, directory TEXT, cover_path TEXT, hidden INTEGER)",
                     "INSERT INTO lutris_games (slug, name, directory, cover_path, hidden) VALUES (?, ?, ?, '', 0)"));

        const auto command = [](const QList<GameEntry> &games, const QString &title) {
            for (const GameEntry &g : games)
                if (g.title == title)
                    return g.customLaunchCommand;
            return QStringLiteral("missing");
        };
        const QList<GameEntry> lutris = GameDiscovery::scanLutris(lutrisDb, dir.filePath("home"));
        QCOMPARE(command(lutris, "Safe"), QString("lutris lutris:rungame/fallout-new-vegas"));
        QCOMPARE(command(lutris, "Hostile"), QString());
        const QList<GameEntry> flatpak = GameDiscovery::scanLutris(flatpakDb, dir.filePath("home"));
        QCOMPARE(command(flatpak, "Safe"), QString("flatpak run net.lutris.Lutris lutris:rungame/fallout-new-vegas"));
        QCOMPARE(command(flatpak, "Hostile"), QString());
        const QList<GameEntry> omakade = GameDiscovery::scanOmakade(omakadeDb);
        QCOMPARE(command(omakade, "Safe"), QString("lutris lutris:rungame/fallout-new-vegas"));
        QCOMPARE(command(omakade, "Hostile"), QString());
    }

    void aDroppedFolderCannotFollowLinks() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString secret = dir.filePath("secret");
        const QString outside = dir.filePath("outside");
        QVERIFY(write(secret, "SECRET"));
        QVERIFY(write(outside + "/id_rsa", "KEY"));
        const QString mod = dir.filePath("mod");
        QVERIFY(write(mod + "/BepInEx/plugins/ok.dll", "OK"));
        QVERIFY(QFile::link(secret, mod + "/BepInEx/plugins/leak.txt"));
        QVERIFY(QFile::link(outside, mod + "/BepInEx/plugins/linked"));

        GameEntry game;
        game.id = "g";
        game.title = "G";
        game.installPath = dir.filePath("game");
        game.loaderType = "Generic";
        QVERIFY(QDir().mkpath(game.installPath));
        const Deployer deployer(dir.filePath("data"));
        ModEntry hint;
        hint.id = hint.name = "m";
        hint.version = "1";
        ModEntry installed;
        QString error;
        QVERIFY2(deployer.installFromPath(game, "Default", mod, hint, &installed, &error), qPrintable(error));
        QDirIterator it(installed.stagingPath, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            const QByteArray body = read(path);
            QVERIFY2(body != "SECRET" && body != "KEY", qPrintable(path + " holds outside data"));
        }
        QCOMPARE(read(secret), QByteArray("SECRET"));
        QCOMPARE(read(outside + "/id_rsa"), QByteArray("KEY"));
        QCOMPARE(read(installed.stagingPath + "/BepInEx/plugins/ok.dll"), QByteArray("OK"));

        const QString only = dir.filePath("only-link");
        QVERIFY(QFile::link(secret, only));
        hint.id = hint.name = "link";
        QVERIFY2(!deployer.installFromPath(game, "Default", only, hint, nullptr, &error), qPrintable(error));
        QCOMPARE(read(secret), QByteArray("SECRET"));
    }
};

QTEST_MAIN(ModboxTests)
#include "modbox_tests.moc"
