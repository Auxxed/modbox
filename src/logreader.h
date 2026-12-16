#pragma once

#include <QDateTime>
#include <QDir>
#include <QList>
#include <QString>

#include "models.h"

struct LoaderLogEntry {
    QString label;
    QString path;
    qint64 totalBytes = 0;
    QDateTime lastModified;
};

struct LoaderLogSnippet {
    bool ok = false;
    QString label;
    QString path;
    QString text;
    bool truncated = false;
    qint64 totalBytes = 0;
};

class LogReader {
public:
    static constexpr qint64 maxReadBytes = 64 * 1024;
    static constexpr int defaultMaxLines = 200;

    // Discovers existing mod loader log files inside the game folder or its Proton prefix.
    // Never follows symlinks that leave the game folder or Proton prefix.
    static QList<LoaderLogEntry> discoverLogs(const GameEntry &game);

    // Reads at most the tail (maxReadBytes / maxLines) of a discovered log file, stripped of control
    // characters and ANSI escapes so it is safe for both QML plain text and terminals.
    static LoaderLogSnippet readTail(const LoaderLogEntry &entry, int maxLines = defaultMaxLines);

    // Removes the user's home folder path (and username inside Wine/Linux paths) before sharing a log.
    static QString redactHome(const QString &text, const QString &homePath = QDir::homePath());
};
