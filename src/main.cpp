// modbox — catch-all Omarchy-native mod manager for Steam/Proton, Omakade, Thunderstore, Nexus, and Recomp games.

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include "appimage.h"
#include "backend.h"
#include "cli.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QStringList arguments;
    for (int i = 0; i < argc; ++i)
        arguments << QString::fromLocal8Bit(argv[i]);

    // Headless commands for scripts, agents, couch-command, and the Omarchy bar plugin
    // run on QCoreApplication so they never require a Wayland display.
    if (Cli::handles(arguments)) {
        QCoreApplication app(argc, argv);
        app.setApplicationName("modbox");
        app.setApplicationVersion(MODBOX_VERSION);
        return Cli::run(arguments);
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName("modbox");
    app.setApplicationVersion(MODBOX_VERSION);
    app.setDesktopFileName("modbox");
    app.setWindowIcon(QIcon::fromTheme("modbox", QIcon(":/modbox.svg")));

    // nxm:// links arrive from the browser, which starts Modbox once per link.
    QString link;
    for (int i = 1; i < arguments.size() && link.isEmpty(); ++i) {
        if (arguments[i].startsWith("nxm://", Qt::CaseInsensitive))
            link = arguments[i];
    }

    // One window: a second start hands its link to the one that is open. The name belongs to the
    // data folder, so a test with its own home never reaches the real window.
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QByteArray data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation).toUtf8();
    const QString channel = (runtime.isEmpty() ? QDir::tempPath() : runtime) + "/modbox-"
                            + QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex().left(12));
    QLocalServer server;
    if (!qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT")) {
        QLocalSocket open;
        open.connectToServer(channel);
        if (open.waitForConnected(300)) {
            open.write(link.toUtf8() + '\n' + qgetenv("XDG_ACTIVATION_TOKEN") + '\n');
            // Without an answer that window hangs, so open a new one after all.
            if (open.waitForReadyRead(2000))
                return 0;
        } else {
            QLocalServer::removeServer(channel);
            server.setSocketOptions(QLocalServer::UserAccessOption);
            server.listen(channel);
        }
    }

    if (!qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT"))
        registerAppImage();
    QQuickStyle::setStyle("Material");

    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;
    backend.loadThunderstoreCommunities();

    QQmlApplicationEngine engine;
    // The list of games holds text too, such as "1-click mods".
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::rescanGames);
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    if (!qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT"))
        backend.checkForNewVersion();

    if (!link.isEmpty())
        QTimer::singleShot(150, &backend, [&backend, link] { backend.handleNxmLink(link); });
    QObject::connect(&server, &QLocalServer::newConnection, &backend, [&] {
        while (QLocalSocket *socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            const auto answer = [&engine, &backend, socket] {
                if (socket->bytesAvailable() > 16 * 1024)
                    return socket->abort();
                if (socket->peek(16 * 1024).count('\n') < 2)
                    return;
                const QString sent = QString::fromUtf8(socket->readLine()).trimmed();
                const QByteArray token = socket->readLine().trimmed();
                socket->write("ok\n");
                socket->flush();
                if (!token.isEmpty())
                    qputenv("XDG_ACTIVATION_TOKEN", token); // Lets this window come to the front
                if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst())) {
                    window->show();
                    window->raise();
                    window->requestActivate();
                }
                if (!sent.isEmpty())
                    backend.handleNxmLink(sent);
            };
            QObject::connect(socket, &QLocalSocket::readyRead, &backend, answer);
            answer();
        }
    });

    // `omarchy agent look app` runs the app offscreen with these set.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
