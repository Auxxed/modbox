#include "baldursgate.h"

#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QXmlStreamReader>
#include <QtEndian>
#include <algorithm>

// The layout of .pak files is described by LSLib, and which modules belong to the game by
// BG3 Mod Manager. Both are under the MIT license.

namespace {

constexpr qsizetype kMaxUnpacked = 16 * 1024 * 1024;
constexpr quint32 kMaxFiles = 60000;

// The game's own modules: id -> folder.
const QHash<QString, QString> &gameModules() {
    static const QHash<QString, QString> modules = {
        {"991c9c7a-fb80-40cb-8f0d-b92d4e80e9b1", "gustav"},     {"28ac9ce2-2aba-8cda-b3b5-6e922f71b6b8", "gustavdev"},
        {"cb555efe-2d9e-131f-8195-a89329d218ea", "gustavx"},    {"ed539163-bb70-431b-96a7-f5b2eda5376b", "shared"},
        {"3d0c5ff8-c95d-c907-ff3e-34b204f1c630", "shareddev"},  {"9dff4c3b-fda7-43de-a763-ce1383039999", "engine"},
        {"b77b6210-ac50-4cb1-a3d5-5702fb9c744c", "honour"},     {"767d0062-d82c-279c-e16b-dfee7fe94cdd", "honourx"},
        {"e842840a-2449-588c-b0c4-22122cfce31b", "diceset_01"}, {"b176a0ac-d79f-ed9d-5a87-5c2c80874e10", "diceset_02"},
        {"e0a4d990-7b9b-8fa9-d7c6-04017c6cf5b1", "diceset_03"}, {"77a2155f-4b35-4f0c-e7ff-4338f91426a4", "diceset_04"},
        {"6efc8f44-cc2a-0273-d4b1-681d3faa411b", "diceset_05"}, {"ee4989eb-aab8-968f-8674-812ea2f4bfd7", "diceset_06"},
        {"bf19bab4-4908-ef39-9065-ced469c0f877", "diceset_07"}, {"630daa32-70f8-3da5-41b9-154fe8410236", "mainui"},
        {"ee5a55ff-eb38-0b27-c5b0-f358dc306d34", "modbrowser"}, {"55ef175c-59e3-b44b-3fb2-8f86acc5d550", "photomode"},
        {"e1ce736b-52e6-e713-e9e7-e6abbb15a198", "crossplayui"},
    };
    return modules;
}

template <typename T> T number(const QByteArray &bytes, qsizetype at) {
    T value = 0;
    for (qsizetype i = sizeof(T) - 1; i >= 0; --i)
        value = T((quint64(value) << 8) | (at + i < bytes.size() ? quint8(bytes[at + i]) : 0));
    return value;
}

QByteArray unpackZstd(const QByteArray &data) {
    for (const QStringList &command : {QStringList{"zstd", "-dc"}, QStringList{"bsdcat"}}) {
        if (QStandardPaths::findExecutable(command.first()).isEmpty())
            continue;
        QProcess process;
        process.setStandardErrorFile(QProcess::nullDevice());
        process.start(command.first(), command.mid(1));
        process.write(data);
        process.closeWriteChannel();
        if (process.waitForFinished(5000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
            return process.readAllStandardOutput();
        process.kill();
        process.waitForFinished();
    }
    return {};
}

struct PakFile {
    quint64 offset = 0, stored = 0, size = 0;
    quint32 part = 0;
    quint8 packing = 0;
};

// Unpacks one file of the .pak that is open.
QByteArray contents(QFile *pak, const PakFile &file) {
    if (file.part != 0 || file.stored == 0 || file.stored > quint64(kMaxUnpacked) || file.size > quint64(kMaxUnpacked)
        || !pak->seek(qint64(file.offset)))
        return {};
    const QByteArray data = pak->read(qint64(file.stored));
    // Some tools write zstd and call it something else.
    if (file.packing != 0 && data.startsWith("\x28\xB5\x2F\xFD"))
        return unpackZstd(data);
    if (file.packing == 1) {
        QByteArray withSize(4, '\0');
        qToBigEndian(quint32(file.size), withSize.data());
        return qUncompress(withSize + data);
    }
    return file.packing == 0 ? data : unpackLz4(data, qsizetype(file.size));
}

struct Entry {
    QString id;
    qsizetype begin = 0, end = 0; // With the line break after it
};

struct List {
    QList<Entry> entries;
    qsizetype place = -1; // Where a new entry goes
    QByteArray indent;    // Before the entries
};

// Finds the entries without changing a byte, so that what the game or the player wrote stays the way it is.
List parseList(const QByteArray &list) {
    static const QRegularExpression tags(QStringLiteral(R"(<!--.*?-->|<(/?)([\w:]+)((?:\s+[\w:]+\s*=\s*(?:"[^"]*"|'[^']*'))*)\s*(/?)>)"),
                                         QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression idOf(QStringLiteral(R"(\sid\s*=\s*["']([^"']*)["'])"));
    static const QRegularExpression valueOf(QStringLiteral(R"(\svalue\s*=\s*["']([^"']*)["'])"));
    const QString text = QString::fromLatin1(list); // One letter per byte, so the places fit both
    const auto lineStart = [&](qsizetype at) {
        while (at > 0 && (text[at - 1] == ' ' || text[at - 1] == '\t'))
            --at;
        return at;
    };
    List out;
    QStringList open;
    for (auto it = tags.globalMatch(text); it.hasNext();) {
        const auto tag = it.next();
        const QString name = tag.captured(2), id = idOf.match(tag.captured(3)).captured(1);
        if (name.isEmpty())
            continue;
        const bool inMods = open.size() >= 2 && open.last() == "children" && open[open.size() - 2] == "node:Mods";
        if (!tag.captured(1).isEmpty()) { // A closing tag
            if (open.isEmpty() || open.last().section(':', 0, 0) != name)
                return {};
            if (inMods) {
                out.place = lineStart(tag.capturedStart());
                return out;
            }
            open.removeLast();
            const bool wasEntry = name == "node" && open.size() >= 2 && open.last() == "children" && open[open.size() - 2] == "node:Mods";
            if (wasEntry && !out.entries.isEmpty()) {
                qsizetype end = tag.capturedEnd();
                while (end < text.size() && (text[end] == '\r' || text[end] == ' ' || text[end] == '\t'))
                    ++end;
                out.entries.last().end = end < text.size() && text[end] == '\n' ? end + 1 : tag.capturedEnd();
            }
            continue;
        }
        if (name == "node" && inMods && tag.captured(4).isEmpty()) {
            const qsizetype begin = lineStart(tag.capturedStart());
            out.entries.append({{}, begin, 0});
            out.indent = list.mid(begin, tag.capturedStart() - begin);
        } else if (name == "attribute" && id == "UUID" && open.size() >= 3 && open[open.size() - 3] == "node:Mods" && !out.entries.isEmpty()) {
            out.entries.last().id = valueOf.match(tag.captured(3)).captured(1).trimmed().toLower();
        }
        if (tag.captured(4).isEmpty())
            open << (name == "node" ? "node:" + id : name);
    }
    return {}; // It ended too early
}

} // namespace

QByteArray unpackLz4(const QByteArray &data, qsizetype size) {
    if (size <= 0 || size > kMaxUnpacked)
        return {};
    QByteArray out;
    out.reserve(size);
    qsizetype at = 0;
    bool broken = false;
    // Lengths from 15 go on in the next bytes, until one isn't 255.
    const auto length = [&](int start) {
        qsizetype total = start;
        for (bool more = start == 15; more;) {
            if (at >= data.size()) {
                broken = true;
                return total;
            }
            const quint8 next = quint8(data[at++]);
            total += next;
            more = next == 255;
        }
        return total;
    };
    while (at < data.size()) {
        const quint8 token = quint8(data[at++]);
        const qsizetype plain = length(token >> 4);
        if (broken || plain > data.size() - at || plain > size - out.size())
            return {};
        out.append(data.constData() + at, plain);
        at += plain;
        if (at == data.size())
            break; // The last piece has nothing to repeat
        if (data.size() - at < 2)
            return {};
        const qsizetype back = number<quint16>(data, at);
        at += 2;
        const qsizetype repeat = length(token & 15) + 4;
        if (broken || back == 0 || back > out.size() || repeat > size - out.size())
            return {};
        for (qsizetype i = 0; i < repeat; ++i)
            out.append(out[out.size() - back]); // May reach into what it is writing
    }
    return out.size() == size ? out : QByteArray();
}

Bg3Mod readBg3Meta(const QByteArray &xml) {
    // Quite a few mods have a bare "&" in their name, which isn't allowed there.
    static const QRegularExpression bare(QStringLiteral("&(?!(?:amp|lt|gt|quot|apos|#\\d+|#x[0-9a-fA-F]+);)"));
    if (const QString text = QString::fromUtf8(xml); text.contains(bare))
        return readBg3Meta(QString(text).replace(bare, "&amp;").toUtf8());
    Bg3Mod mod;
    QHash<QString, QString> needed;
    QStringList nodes;
    QString neededId, neededName;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        const bool isNode = reader.name() == QLatin1StringView("node");
        if (reader.isStartElement() && isNode) {
            nodes << reader.attributes().value("id").toString();
            neededId.clear();
            neededName.clear();
        } else if (reader.isEndElement() && isNode && !nodes.isEmpty()) {
            if (nodes.last() == "ModuleShortDesc" && nodes.contains("Dependencies") && !neededId.isEmpty())
                needed.insert(neededId, neededName);
            nodes.removeLast();
        } else if (reader.isStartElement() && reader.name() == QLatin1StringView("attribute") && !nodes.isEmpty()) {
            const QString key = reader.attributes().value("id").toString(), value = reader.attributes().value("value").toString().trimmed();
            if (nodes.last() == "ModuleInfo") {
                if (QString *field = key == "UUID" ? &mod.id : key == "Name" ? &mod.name : key == "Folder" ? &mod.folder : key == "MD5" ? &mod.md5
                                     : key == "Version64" ? &mod.version : key == "PublishHandle" ? &mod.handle : nullptr)
                    *field = value;
            } else if (nodes.last() == "ModuleShortDesc" && nodes.contains("Dependencies")) {
                if (key == "UUID")
                    neededId = value.toLower();
                else if (key == "Name")
                    neededName = value;
            }
        }
    }
    mod.id = mod.id.toLower();
    if (mod.folder.isEmpty() || gameModules().contains(mod.id))
        mod.id.clear();
    if (mod.name.isEmpty())
        mod.name = mod.folder;
    for (auto it = needed.cbegin(); it != needed.cend(); ++it) {
        if (!gameModules().contains(it.key()))
            mod.needs.insert(it.key(), it.value());
    }
    return mod;
}

Bg3Mod readBg3Pak(const QString &path) {
    QFile pak(path);
    if (!pak.open(QIODevice::ReadOnly))
        return {};
    const QByteArray header = pak.read(20);
    if (header.size() < 20 || !header.startsWith("LSPK"))
        return {};
    const quint32 version = number<quint32>(header, 4);
    const bool isNew = version == 18;
    if (!isNew && version != 15 && version != 16)
        return {};
    const QByteArray counts = pak.seek(qint64(number<quint64>(header, 8))) ? pak.read(8) : QByteArray();
    if (counts.size() < 8)
        return {};
    const quint32 count = number<quint32>(counts, 0), stored = number<quint32>(counts, 4);
    const qsizetype each = isNew ? 272 : 296;
    if (count == 0 || count > kMaxFiles || stored > quint32(kMaxUnpacked))
        return {};
    const QByteArray files = unpackLz4(pak.read(stored), qsizetype(count) * each);

    Bg3Mod best;
    bool hasOwnFiles = false, replacesGame = false;
    const QString fileName = path.section('/', -1).toLower();
    const QList<QString> folders = gameModules().values();
    const QSet<QString> gameFolders = QSet<QString>(folders.begin(), folders.end()) + QSet<QString>{"game"};
    for (qsizetype at = 0; at < files.size(); at += each) {
        QByteArray raw = files.mid(at, 256);
        if (const qsizetype end = raw.indexOf('\0'); end >= 0)
            raw.truncate(end);
        const QString name = QString::fromUtf8(raw).replace('\\', '/').toLower();
        const QStringList parts = name.split('/');
        if (parts.size() < 3 || (parts[0] != "mods" && parts[0] != "public"))
            continue;
        if (parts.last() != "meta.lsx") {
            // New pictures for the interface go into the game's folder, but they are the mod's own.
            const bool isOwn = !gameFolders.contains(parts[1]) || name.startsWith("public/game/gui/assets/");
            (isOwn ? hasOwnFiles : replacesGame) = true;
            continue;
        }
        if (parts.size() != 3 || parts[0] != "mods")
            continue;
        PakFile file;
        if (isNew) {
            file.offset = number<quint32>(files, at + 256) | (quint64(number<quint16>(files, at + 260)) << 32);
            file.part = quint8(files[at + 262]);
            file.packing = quint8(files[at + 263]) & 15;
            file.stored = number<quint32>(files, at + 264);
            file.size = number<quint32>(files, at + 268);
        } else {
            file.offset = number<quint64>(files, at + 256);
            file.stored = number<quint64>(files, at + 264);
            file.size = number<quint64>(files, at + 272);
            file.part = number<quint32>(files, at + 280);
            file.packing = number<quint32>(files, at + 284) & 15;
        }
        if (file.packing == 0)
            file.size = file.stored;
        const Bg3Mod found = readBg3Meta(contents(&pak, file));
        // With more than one, the mod is the one the file is called after.
        if (!found.id.isEmpty() && (best.id.isEmpty() || fileName.contains(parts[1])))
            best = found;
    }
    if (replacesGame && !hasOwnFiles)
        best.id.clear();
    return best;
}

QByteArray emptyBg3List() {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<save>\n"
           "    <version major=\"4\" minor=\"8\" revision=\"0\" build=\"10\"/>\n"
           "    <region id=\"ModuleSettings\">\n"
           "        <node id=\"root\">\n"
           "            <children>\n"
           "                <node id=\"Mods\">\n"
           "                    <children>\n"
           "                        <node id=\"ModuleShortDesc\">\n"
           "                            <attribute id=\"Folder\" type=\"LSString\" value=\"GustavX\"/>\n"
           "                            <attribute id=\"MD5\" type=\"LSString\" value=\"\"/>\n"
           "                            <attribute id=\"Name\" type=\"LSString\" value=\"GustavX\"/>\n"
           "                            <attribute id=\"PublishHandle\" type=\"uint64\" value=\"0\"/>\n"
           "                            <attribute id=\"UUID\" type=\"guid\" value=\"cb555efe-2d9e-131f-8195-a89329d218ea\"/>\n"
           "                            <attribute id=\"Version64\" type=\"int64\" value=\"36028797018963968\"/>\n"
           "                        </node>\n"
           "                    </children>\n"
           "                </node>\n"
           "            </children>\n"
           "        </node>\n"
           "    </region>\n"
           "</save>\n";
}

QStringList bg3ListIds(const QByteArray &list, bool *readable) {
    const List parsed = parseList(list);
    *readable = parsed.place >= 0;
    QStringList ids;
    for (const Entry &entry : parsed.entries)
        ids << entry.id;
    return ids;
}

QByteArray addToBg3List(const QByteArray &list, const QList<Bg3Mod> &mods) {
    const List parsed = parseList(list);
    if (parsed.place < 0)
        return list;
    const QByteArray indent = parsed.indent.isEmpty() ? QByteArray(24, ' ') : parsed.indent;
    const QByteArray lineEnd = list.contains("\r\n") ? "\r\n" : "\n";
    QByteArray added;
    for (const Bg3Mod &mod : mods) {
        const auto line = [&](const char *id, const char *type, const QString &value) {
            added += indent + "    <attribute id=\"" + id + "\" type=\"" + type + "\" value=\"" + value.toHtmlEscaped().toUtf8() + "\"/>" + lineEnd;
        };
        const auto numberOr = [](const QString &text, const char *otherwise) {
            static const QRegularExpression digits(QStringLiteral("^\\d{1,20}$"));
            return digits.match(text).hasMatch() ? text : QString::fromLatin1(otherwise);
        };
        added += indent + "<node id=\"ModuleShortDesc\">" + lineEnd;
        line("Folder", "LSString", mod.folder);
        line("MD5", "LSString", mod.md5);
        line("Name", "LSString", mod.name);
        line("PublishHandle", "uint64", numberOr(mod.handle, "0"));
        line("UUID", "guid", mod.id);
        line("Version64", "int64", numberOr(mod.version, "36028797018963968")); // 1.0.0.0
        added += indent + "</node>" + lineEnd;
    }
    return list.left(parsed.place) + added + list.mid(parsed.place);
}

QByteArray removeFromBg3List(const QByteArray &list, const QStringList &ids) {
    QByteArray out = list;
    const QList<Entry> entries = parseList(list).entries;
    for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
        if (!it->id.isEmpty() && ids.contains(it->id, Qt::CaseInsensitive))
            out.remove(it->begin, it->end - it->begin);
    }
    return out;
}
