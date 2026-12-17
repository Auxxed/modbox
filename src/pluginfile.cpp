#include "pluginfile.h"

#include <QCollator>
#include <QFile>
#include <QMap>
#include <QSet>
#include <QtEndian>
#include <algorithm>

PluginHeaderInfo readPluginHeader(const QString &path) {
    PluginHeaderInfo info;
    const QString lowerPath = path.toLower();
    info.isMaster = lowerPath.endsWith(".esm");
    info.isLight = lowerPath.endsWith(".esl");

    // The names come early in the first record, which can go on for megabytes after that.
    constexpr qint64 enough = 1024 * 1024;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return info;
    const QByteArray raw = file.read(enough);
    if (!raw.startsWith("TES4") || raw.size() < 24)
        return info;
    // Oblivion's records start with 20 bytes, those of the later games with 24.
    const qsizetype header = raw.mid(20, 4) == "HEDR" ? 20 : raw.mid(24, 4) == "HEDR" ? 24 : 0;
    if (header == 0)
        return info;

    info.valid = true;
    const quint32 flags = qFromLittleEndian<quint32>(raw.constData() + 8);
    if (flags & 0x00000001u)
        info.isMaster = true;
    if (flags & 0x00000200u)
        info.isLight = true;

    const qsizetype end = std::min<qsizetype>(raw.size(), header + qFromLittleEndian<quint32>(raw.constData() + 4));
    qsizetype longSize = 0; // Fields over 64 kB have their size in a field before them
    for (qsizetype at = header; at + 6 <= end && info.masters.size() < 255;) {
        const QByteArrayView type(raw.constData() + at, 4);
        const qsizetype size = longSize > 0 ? longSize : qFromLittleEndian<quint16>(raw.constData() + at + 4);
        longSize = 0;
        at += 6;
        if (size > end - at)
            break;
        if (type == "XXXX" && size == 4)
            longSize = qFromLittleEndian<quint32>(raw.constData() + at);
        else if (type == "MAST")
            info.masters << QString::fromLatin1(raw.constData() + at, qstrnlen(raw.constData() + at, size));
        at += size;
    }
    info.masters.removeAll(QString());
    return info;
}

QStringList pluginMasters(const QString &path) {
    return readPluginHeader(path).masters;
}

bool isPluginFile(const QString &name) {
    return name.endsWith(".esp") || name.endsWith(".esm") || name.endsWith(".esl");
}

bool isDataFile(const QString &name) {
    return isPluginFile(name) || name.endsWith(".bsa") || name.endsWith(".ba2");
}

bool isDataFolder(const QString &name) {
    static const QSet<QString> folders = {
        "meshes", "textures", "scripts", "interface", "sound", "music", "strings", "seq", "grass", "menus", "shaders", "fonts", "facegen",
        "trees", "lodsettings", "shadersfx", "materials", "vis", "video", "geometries", "particles", "terrain", "planetdata", "dialogueviews",
        "skse", "f4se", "nvse", "obse", "fose", "sfse", "mcm", "uio", "config", "aaf",
        "netscriptframework", "source", "calientetools", "bodyslide", "nemesis_engine",
        "pandora_behaviour_engine", "distantlod", "edit scripts", "lightplacer", "particlelights", "pbrnifpatcher", "pbrtexturesets",
    };
    return folders.contains(name);
}

QStringList modParts(const QStringList &files, const QString &kind) {
    if (kind.isEmpty())
        return {};
    static const QSet<QString> inCyberpunk = {"archive", "bin", "engine", "mods", "r6", "red4ext", "tools"};
    static const QSet<QString> inBg3 = {"bin", "data", "generated", "public", "mods", "localization", "video", "nativemods"};
    const auto isFile = [&](const QString &name) {
        return kind == "Cyberpunk" ? name.endsWith(".archive") || name.endsWith(".xl") : kind == "BG3" ? name.endsWith(".pak") : isDataFile(name);
    };
    const auto isFolder = [&](const QString &name) {
        return kind == "Cyberpunk" ? inCyberpunk.contains(name) : kind == "BG3" ? inBg3.contains(name) : name == "data" || isDataFolder(name);
    };
    QString outer; // One folder around all of them
    for (int depth = 0; depth < 2; ++depth) {
        QMap<QString, bool> folders; // Whether each looks like a mod
        for (const QString &file : files) {
            if (!file.startsWith(outer))
                continue;
            const QStringList path = file.mid(outer.size()).split('/', Qt::SkipEmptyParts);
            const QString first = path.value(0).toLower(), second = path.value(1).toLower();
            if (path.size() < 2) {
                if (isFile(first) || (kind == "Cyberpunk" && first == "info.json")) // That one is a mod for REDmod
                    return {};
                continue;
            }
            if (isFolder(first))
                return {};
            if (first != "fomod" && first != "__macosx")
                folders[path[0]] |= path.size() == 2 ? isFile(second) : isFolder(second);
        }
        QStringList parts;
        for (auto it = folders.cbegin(); it != folders.cend(); ++it) {
            if (it.value())
                parts << outer + it.key();
        }
        if (parts.size() > 60)
            return {}; // Nobody packs a mod like that
        if (!parts.isEmpty()) {
            QCollator byNumber;
            byNumber.setNumericMode(true);
            byNumber.setCaseSensitivity(Qt::CaseInsensitive);
            std::sort(parts.begin(), parts.end(), byNumber);
            return parts;
        }
        if (folders.size() != 1)
            return {};
        outer += folders.firstKey() + "/";
    }
    return {};
}
