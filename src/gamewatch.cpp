#include "gamewatch.h"

#include "logreader.h"
#include "modhunt.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>

GameWatch::GameWatch(QObject *parent) : QObject(parent) {
    m_timer.setInterval(2000);
    connect(&m_timer, &QTimer::timeout, this, &GameWatch::poll);
}

void GameWatch::watch(const GameEntry &game, bool modded) {
    m_game = game;
    m_modded = modded;
    m_running = false;
    m_since.start();
    m_startedAt = QDateTime::currentDateTime();
    m_timer.start();
}

void GameWatch::stop() {
    m_timer.stop();
    m_running = false;
    m_game = GameEntry();
}

bool GameWatch::isGameProcess(const QStringList &args, const GameEntry &game) {
    if (args.isEmpty() || QFileInfo(args.first()).fileName().startsWith("modbox", Qt::CaseInsensitive))
        return false;
    const QString appIdArg = game.appId.isEmpty() || game.source != "Steam" ? QString() : "AppId=" + game.appId;
    const QString root = QDir::cleanPath(game.installPath);
    if (root.isEmpty() || root == "/" || root == QDir::homePath())
        return !appIdArg.isEmpty() && args.contains(appIdArg);
    QString windowsRoot = "Z:" + root;
    windowsRoot.replace('/', '\\');
    // Something else may have a file of the game open, such as an editor with a mod's settings.
    static const QStringList programs = {".exe", ".bat", ".dll", ".sh", ".x86_64", ".x86", ".jar", ".py", ".love"};
    for (qsizetype i = 0; i < args.size(); ++i) {
        const QString &arg = args[i];
        if (!appIdArg.isEmpty() && arg == appIdArg)
            return true;
        if ((arg.startsWith(root + "/") || arg.startsWith(windowsRoot + "\\", Qt::CaseInsensitive))
            && (i == 0 || std::any_of(programs.cbegin(), programs.cend(), [&](const QString &end) { return arg.endsWith(end, Qt::CaseInsensitive); })))
            return true;
    }
    return false;
}

bool GameWatch::anyRunning(const GameEntry &game, const QString &proc) {
    const QDir dir(proc);
    const QString self = QString::number(QCoreApplication::applicationPid());
    GameEntry real = game;
    if (const QString folder = QFileInfo(game.installPath).canonicalFilePath(); !folder.isEmpty())
        real.installPath = folder;
    for (const QString &pid : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (pid == self || pid.isEmpty() || !pid.at(0).isDigit())
            continue;
        QFile cmdline(dir.filePath(pid + "/cmdline"));
        if (!cmdline.open(QIODevice::ReadOnly))
            continue;
        const QByteArray raw = cmdline.read(32768);
        QStringList args;
        for (const QByteArray &a : raw.split('\0')) {
            if (!a.isEmpty())
                args << QString::fromLocal8Bit(a);
        }
        // A script in the game's folder starts it as "./Game", so where the program really is counts too.
        const QString program = QFile::symLinkTarget(dir.filePath(pid + "/exe"));
        if (isGameProcess(args, game) || (!program.isEmpty() && !args.isEmpty() && (isGameProcess({program}, game) || isGameProcess({program}, real))))
            return true;
    }
    return false;
}

void GameWatch::poll() {
    const bool there = anyRunning(m_game);
    if (!m_running) {
        if (there) {
            m_running = true;
            m_since.start();
            m_startedAt = QDateTime::currentDateTime();
            emit started(m_game.id);
        } else if (m_since.elapsed() > kWaitSeconds * 1000) {
            stop(); // It never started, or not where Modbox can see it
        }
        return;
    }
    if (there)
        return;
    const QString id = m_game.id;
    const int seconds = int(m_since.elapsed() / 1000);
    const bool modded = m_modded;
    const QDateTime since = m_startedAt;
    stop();
    emit ended(id, seconds, modded, since);
}

QVariantMap GameWatch::blame(const QString &logText, const QList<ModEntry> &mods) {
    static const QRegularExpression bad(QStringLiteral("\\b(error|exception|fatal|crash(ed)?|failed|could ?n[o']t load|unhandled)\\b"),
                                        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression strong(QStringLiteral("\\b(exception|fatal|crash(ed)?|failed|could ?n[o']t load|unhandled)\\b"),
                                           QRegularExpression::CaseInsensitiveOption);
    // Lines that say nothing about why: no errors at all, or the crash handler failing to name a function.
    static const QRegularExpression harmless(QStringLiteral("\\b(0|no) (errors|exceptions)\\b|without errors|SymGetSymFromAddr|SymGetLineFromAddr"),
                                             QRegularExpression::CaseInsensitiveOption);
    const auto words = [](const QString &name) {
        return QRegularExpression("(^|[^A-Za-z0-9])" + QRegularExpression::escape(name) + "($|[^A-Za-z0-9])", QRegularExpression::CaseInsensitiveOption);
    };
    QString firstLine, firstStrong;
    QVariantMap byName, byLoader;
    for (const QString &raw : logText.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || !bad.match(line).hasMatch() || harmless.match(line).hasMatch())
            continue;
        if (firstLine.isEmpty())
            firstLine = line.left(240);
        if (firstStrong.isEmpty() && strong.match(line).hasMatch())
            firstStrong = line.left(240);
        QString linePath = line;
        linePath.replace('\\', '/');
        for (const ModEntry &m : mods) {
            if (!m.enabled)
                continue;
            const QVariantMap found{{"line", line.left(240)}, {"blamedId", m.id}, {"blamedName", m.name}};
            // A file the mod put there, named by its folder and name: the surest sign.
            for (const QString &file : m.files) {
                const QString tail = file.section('/', -2);
                if (tail.contains('/') && tail.size() >= 8 && linePath.contains(tail, Qt::CaseInsensitive) && !ModHunt::isBase(m))
                    return found;
            }
            bool named = false;
            for (const QString &name : {m.name, m.id.section('-', 1)}) {
                if (name.size() >= 4 && words(name).match(line).hasMatch())
                    named = true;
            }
            if (!named)
                continue;
            if (!ModHunt::isBase(m) && byName.isEmpty())
                byName = found;
            else if (byLoader.isEmpty())
                byLoader = found; // The loader names itself in its own lines: only if nothing else is named
        }
    }
    if (!byName.isEmpty())
        return byName;
    if (!byLoader.isEmpty())
        return byLoader;
    const QString line = firstStrong.isEmpty() ? firstLine : firstStrong;
    return line.isEmpty() ? QVariantMap() : QVariantMap{{"line", line}};
}

QVariantMap GameWatch::crashHints(const GameEntry &game, const QList<ModEntry> &mods, const QDateTime &since) {
    QVariantMap unnamed;
    for (const LoaderLogEntry &log : LogReader::discoverLogs(game)) {
        if (log.lastModified < since.addSecs(-5))
            continue; // From an earlier start
        QVariantMap found = blame(LogReader::readTail(log, 400).text, mods);
        if (found.isEmpty())
            continue;
        found.insert("log", log.label);
        found.insert("line", LogReader::redactHome(found.value("line").toString()));
        if (found.contains("blamedId"))
            return found;
        if (unnamed.isEmpty())
            unnamed = found;
    }
    return unnamed;
}
