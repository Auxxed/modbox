// modbox — catch-all Omarchy-native mod manager for Steam/Proton, Omakade, Thunderstore, Nexus, and Recomp games.

#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "cli.h"
#include "theme.h"
#include "translator.h"

namespace {

QString ipcServerName() {
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = QStringLiteral("default");
    return QStringLiteral("modbox-ipc-") + user;
}

} // namespace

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

    QString nxmArg;
    for (int i = 1; i < arguments.size(); ++i) {
        if (arguments[i].startsWith("nxm://", Qt::CaseInsensitive)) {
            nxmArg = arguments[i];
            break;
        }
    }

    // Forward nxm:// links (or focus) to an already-running Modbox window instead of spawning duplicates.
    const bool screenshotRun = !qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT").isEmpty();
    const QString serverName = ipcServerName();
    if (!screenshotRun) {
        QLocalSocket probe;
        probe.connectToServer(serverName);
        if (probe.waitForConnected(200)) {
            const QByteArray msg = nxmArg.isEmpty() ? QByteArray("FOCUS\n") : (nxmArg.toUtf8() + "\n");
            probe.write(msg);
            probe.flush();
            probe.waitForBytesWritten(500);
            probe.disconnectFromServer();
            return 0;
        }
    }

    QQuickStyle::setStyle("Material");

    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;
    backend.loadThunderstoreCommunities();

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    QLocalServer ipcServer;
    if (!screenshotRun) {
        QLocalServer::removeServer(serverName);
        if (ipcServer.listen(serverName)) {
            QObject::connect(&ipcServer, &QLocalServer::newConnection, &app, [&ipcServer, &backend, &engine]() {
                while (QLocalSocket *sock = ipcServer.nextPendingConnection()) {
                    QObject::connect(sock, &QLocalSocket::readyRead, sock, [sock, &backend, &engine]() {
                        const QString payload = QString::fromUtf8(sock->readAll()).trimmed();
                        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst())) {
                            window->show();
                            window->raise();
                            window->requestActivate();
                        }
                        if (payload.startsWith("nxm://", Qt::CaseInsensitive))
                            backend.handleNxmLink(payload);
                    });
                    QObject::connect(sock, &QLocalSocket::disconnected, sock, &QObject::deleteLater);
                }
            });
        }
    }

    // Handle nxm:// mod download links passed by the browser via xdg-mime.
    if (!nxmArg.isEmpty()) {
        QTimer::singleShot(150, &backend, [&backend, nxmArg]() {
            backend.handleNxmLink(nxmArg);
        });
    }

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
