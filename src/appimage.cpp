#include "appimage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

void registerAppImage() {
    const QString file = qEnvironmentVariable("APPIMAGE"), inside = qEnvironmentVariable("APPDIR");
    if (!QFileInfo(file).isFile() || !QFileInfo::exists(inside + "/usr/bin/modbox"))
        return;
    // The last folder in PATH is the AppImage's own, see packaging/build-appimage.
    if (const QString other = QStandardPaths::findExecutable("modbox"); !other.isEmpty() && !other.startsWith(inside + "/"))
        return;

    const QString mark = QStringLiteral("X-Modbox-AppImage=true");
    const QString share = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const auto save = [](const QString &path, const QByteArray &text) {
        QDir().mkpath(QFileInfo(path).path());
        QSaveFile out(path);
        return out.open(QIODevice::WriteOnly) && out.write(text) == text.size() && out.commit();
    };
    const auto read = [](const QString &path) {
        QFile in(path);
        return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
    };
    // In quotes, four characters need a backslash, and in this kind of file every backslash is written twice.
    QString program = file;
    program.replace(QRegularExpression("([\\\\\"`$])"), "\\\\1").replace('\\', "\\\\").replace('%', "%%");
    bool changed = false;
    for (const QString &name : {QStringLiteral("/applications/modbox.desktop"), QStringLiteral("/applications/zz-modbox-nxm.desktop")}) {
        const QByteArray now = read(share + name);
        if (!now.isEmpty() && !now.contains(mark.toUtf8()))
            continue; // Somebody made their own
        QString entry = QString::fromUtf8(read(inside + "/usr/share" + name));
        entry.replace("\nExec=modbox ", "\n" + mark + "\nExec=\"" + program + "\" ");
        if (entry.contains(mark) && entry.toUtf8() != now)
            changed |= save(share + name, entry.toUtf8());
    }
    if (!changed)
        return;
    const QString icon = QStringLiteral("/icons/hicolor/scalable/apps/modbox.svg");
    save(share + icon, read(inside + "/usr/share" + icon));
    QProcess::startDetached("update-desktop-database", {share + "/applications"});
}
