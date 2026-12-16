#include "pluginfile.h"

#include <QFile>
#include <QtEndian>

QStringList pluginMasters(const QString &path) {
    // The names come early in the first record, which can go on for megabytes after that.
    constexpr qint64 enough = 1024 * 1024;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray raw = file.read(enough);
    if (!raw.startsWith("TES4"))
        return {};
    // Oblivion's records start with 20 bytes, those of the later games with 24.
    const qsizetype header = raw.mid(20, 4) == "HEDR" ? 20 : raw.mid(24, 4) == "HEDR" ? 24 : 0;
    if (header == 0)
        return {};

    QStringList masters;
    const qsizetype end = std::min<qsizetype>(raw.size(), header + qFromLittleEndian<quint32>(raw.constData() + 4));
    qsizetype longSize = 0; // Fields over 64 kB have their size in a field before them
    for (qsizetype at = header; at + 6 <= end && masters.size() < 255;) {
        const QByteArrayView type(raw.constData() + at, 4);
        const qsizetype size = longSize > 0 ? longSize : qFromLittleEndian<quint16>(raw.constData() + at + 4);
        longSize = 0;
        at += 6;
        if (size > end - at)
            break;
        if (type == "XXXX" && size == 4)
            longSize = qFromLittleEndian<quint32>(raw.constData() + at);
        else if (type == "MAST")
            masters << QString::fromLatin1(raw.constData() + at, qstrnlen(raw.constData() + at, size));
        at += size;
    }
    masters.removeAll(QString());
    return masters;
}
