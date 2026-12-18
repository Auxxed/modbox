#include "stardew.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>
#include <algorithm>

QJsonObject readRelaxedJson(QByteArray text) {
    if (text.startsWith("\xEF\xBB\xBF"))
        text.remove(0, 3);
    if (const QJsonObject strict = QJsonDocument::fromJson(text).object(); !strict.isEmpty())
        return strict;
    QByteArray clean;
    for (qsizetype at = 0; at < text.size();) {
        qsizetype next = at + 1;
        if (text[at] == '"') {
            while (next < text.size() && text[next] != '"')
                next += text[next] == '\\' ? 2 : 1;
            next = std::min(next + 1, text.size());
        } else if (const QByteArray two = text.mid(at, 2); two == "//" || two == "/*") {
            const qsizetype end = two == "//" ? text.indexOf('\n', at) : text.indexOf("*/", at + 2);
            at = end < 0 ? text.size() : two == "//" ? end : end + 2;
            continue;
        } else if (text[at] == '}' || text[at] == ']') {
            const QByteArray before = clean.trimmed();
            if (before.endsWith(','))
                clean.truncate(clean.lastIndexOf(','));
        }
        clean += text.mid(at, next - at);
        at = next;
    }
    return QJsonDocument::fromJson(clean).object();
}

QList<SmapiMod> smapiModsIn(const QString &folder) {
    constexpr qint64 enough = 1024 * 1024;
    // SMAPI itself doesn't care how the names in there are written.
    const auto text = [](const QJsonObject &object, const char *key) -> QJsonValue {
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key().compare(QLatin1StringView(key), Qt::CaseInsensitive) == 0)
                return it.value();
        }
        return {};
    };
    QList<SmapiMod> mods;
    QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QFile file(it.next());
        if (it.fileName().compare("manifest.json", Qt::CaseInsensitive) != 0 || !file.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject manifest = readRelaxedJson(file.read(enough));
        SmapiMod mod;
        mod.id = text(manifest, "UniqueID").toString().trimmed();
        if (mod.id.isEmpty())
            continue; // Some mods have files of that name for other things
        const QString inside = QDir(folder).relativeFilePath(it.filePath());
        mod.folder = inside.contains('/') ? inside.section('/', 0, -2) : QString();
        mod.name = text(manifest, "Name").toString();
        mod.author = text(manifest, "Author").toString();
        mod.version = text(manifest, "Version").toString();
        mod.description = text(manifest, "Description").toString();
        mod.packFor = text(text(manifest, "ContentPackFor").toObject(), "UniqueID").toString().trimmed();
        if (!mod.packFor.isEmpty())
            mod.needs << mod.packFor;
        for (const QJsonValue &v : text(manifest, "UpdateKeys").toArray()) {
            if (const QString key = v.toString().trimmed(); !key.isEmpty())
                mod.updateKeys << key;
        }
        for (const QJsonValue &v : text(manifest, "Dependencies").toArray()) {
            const QString id = text(v.toObject(), "UniqueID").toString().trimmed();
            if (!id.isEmpty() && text(v.toObject(), "IsRequired").toVariant().toString() != "false" && !mod.needs.contains(id, Qt::CaseInsensitive))
                mod.needs << id;
        }
        mods << mod;
    }
    std::sort(mods.begin(), mods.end(), [](const SmapiMod &a, const SmapiMod &b) { return a.folder < b.folder; });
    return mods;
}

QByteArray smapiUpdateQuestion(const QList<SmapiMod> &mods, const QString &smapiVersion) {
    QJsonArray asked;
    for (const SmapiMod &mod : mods) {
        asked.append(QJsonObject{{"id", mod.id}, {"updateKeys", QJsonArray::fromStringList(mod.updateKeys)},
                                 {"installedVersion", mod.version.isEmpty() ? QStringLiteral("0.0.0") : mod.version}, {"isBroken", false}});
    }
    return QJsonDocument(QJsonObject{{"mods", asked}, {"apiVersion", smapiVersion}, {"platform", "Linux"}, {"includeExtendedMetadata", false}})
        .toJson(QJsonDocument::Compact);
}

QHash<QString, SmapiUpdate> readSmapiUpdates(const QByteArray &answer, bool *understood) {
    QHash<QString, SmapiUpdate> updates;
    const QJsonDocument doc = QJsonDocument::fromJson(answer);
    if (understood)
        *understood = doc.isArray();
    for (const QJsonValue &v : doc.array()) {
        const QJsonObject mod = v.toObject(), newer = mod.value("suggestedUpdate").toObject();
        const QString id = mod.value("id").toString().trimmed().toLower(), version = newer.value("version").toString().trimmed();
        const QUrl url(newer.value("url").toString().trimmed());
        if (id.isEmpty() || version.isEmpty())
            continue;
        // Only a web page: the answer comes from the internet.
        updates.insert(id, {version, url.isValid() && (url.scheme() == "https" || url.scheme() == "http") ? url.toString() : QString()});
    }
    return updates;
}

QHash<QString, QString> placeStardewFiles(const QStringList &files, const QList<SmapiMod> &mods, const QString &modId) {
    QHash<QString, QString> places;
    if (isSmapi(files)) {
        for (const QString &file : files)
            places.insert(file, file);
        return places;
    }
    const bool isOneMod = std::any_of(mods.cbegin(), mods.cend(), [](const SmapiMod &mod) { return mod.folder.isEmpty(); });
    for (const QString &file : files) {
        const QString top = file.section('/', 0, 0).toLower();
        if (!isOneMod && top == "content" && file.contains('/')) {
            places.insert(file, "Content/" + file.section('/', 1)); // Replaces the game's own files
            continue;
        }
        const QString inMods = top == "mods" && file.contains('/') ? file.section('/', 1) : file;
        if (isOneMod || (mods.isEmpty() && !inMods.contains('/')))
            places.insert(file, "Mods/" + modId + "/" + inMods);
        else if (inMods.contains('/')) // What is next to the mods' folders is there to be read
            places.insert(file, "Mods/" + inMods);
    }

    // The mod Alternative Textures asks for its files by their exact names. On Windows any spelling will do.
    static const QRegularExpression texture(QStringLiteral("^textures/((?:.*/)?)([^/]+)$"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression fixedName(QStringLiteral("^texture(?:_\\d+)?\\.(?:png|json)$"), QRegularExpression::CaseInsensitiveOption);
    for (const SmapiMod &mod : mods) {
        if (mod.packFor.compare("PeacefulEnd.AlternativeTextures", Qt::CaseInsensitive) != 0)
            continue;
        const QString folder = mod.folder.isEmpty() ? QString() : mod.folder + "/";
        for (auto it = places.begin(); it != places.end(); ++it) {
            if (!it.key().startsWith(folder))
                continue;
            const QString inside = it.key().mid(folder.size());
            if (const auto match = texture.match(inside); match.hasMatch()) {
                const QString name = match.captured(2);
                it.value().chop(inside.size());
                it.value() += "Textures/" + match.captured(1) + (fixedName.match(name).hasMatch() ? name.toLower() : name);
            }
        }
    }
    return places;
}

bool isSmapi(const QStringList &files) {
    return files.contains(QLatin1StringView("StardewModdingAPI.dll"));
}

QString smapiPayload(const QString &folder) {
    for (const QString &outer : QStringList{""} + QDir(folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString path = folder + "/" + outer + "/internal/linux/install.dat";
        if (QFileInfo(path).isFile())
            return QDir::cleanPath(path);
    }
    return {};
}

bool prepareSmapi(const QString &folder) {
    const QDir dir(folder);
    if (!dir.exists("StardewModdingAPI.dll") || !dir.exists("StardewModdingAPI") || !dir.exists("unix-launcher.sh"))
        return false;
    // Steam starts the game by this name.
    if (!QDir().rename(dir.filePath("unix-launcher.sh"), dir.filePath("StardewValley")))
        return false;
    for (const char *program : {"StardewValley", "StardewModdingAPI"}) {
        const QString path = dir.filePath(program);
        if (!QFile::setPermissions(path, QFile::permissions(path) | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther))
            return false;
    }
    return true;
}

bool followGame(const QString &gameFolder, const QString &smapiFolder) {
    const QString from = gameFolder + "/Stardew Valley.deps.json", to = smapiFolder + "/StardewModdingAPI.deps.json";
    if (!QFileInfo::exists(smapiFolder + "/StardewModdingAPI.dll") || !QFileInfo::exists(from))
        return true;
    QFile games(from), ours(to);
    if (!games.open(QIODevice::ReadOnly))
        return false;
    const QByteArray list = games.readAll();
    if (ours.open(QIODevice::ReadOnly) && ours.readAll() == list)
        return true;
    QSaveFile out(to);
    return out.open(QIODevice::WriteOnly) && out.write(list) == list.size() && out.commit();
}

bool hasSmapi(const QString &gameFolder) {
    const QFileInfo program(gameFolder + "/StardewModdingAPI.dll");
    return program.isFile() && !program.isSymLink();
}

bool isLinuxStardew(const QString &gameFolder) {
    return !QFileInfo::exists(gameFolder + "/Stardew Valley.exe");
}

bool mustBeCopied(const QString &gamePath) {
    return !gamePath.contains('/') && gamePath.startsWith("StardewModdingAPI");
}
