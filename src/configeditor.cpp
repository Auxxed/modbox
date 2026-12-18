#include "configeditor.h"

#include "deployer.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

constexpr qint64 kMaxConfigBytes = 8 * 1024 * 1024;

bool isSupportedConfigExt(const QString &path) {
    const QString lower = path.toLower();
    return lower.endsWith(".cfg") || lower.endsWith(".ini") || lower.endsWith(".toml");
}

QString decodePreservingBytes(const QByteArray &bytes, bool *isUtf8Out) {
    const bool validUtf8 = QUtf8StringView(bytes).isValidUtf8();
    if (isUtf8Out)
        *isUtf8Out = validUtf8;
    return validUtf8 ? QString::fromUtf8(bytes) : QString::fromLatin1(bytes);
}

QString inferType(const QString &value, const QString &hintLine) {
    const QString lowerHint = hintLine.toLower();
    if (lowerHint.contains("boolean") || value.compare("true", Qt::CaseInsensitive) == 0
        || value.compare("false", Qt::CaseInsensitive) == 0) {
        return QStringLiteral("bool");
    }
    bool okDouble = false;
    const double parsed = value.toDouble(&okDouble);
    if (okDouble && !std::isfinite(parsed))
        return QStringLiteral("string");
    if (okDouble || lowerHint.contains("int32") || lowerHint.contains("single") || lowerHint.contains("double"))
        return QStringLiteral("number");
    return QStringLiteral("string");
}

} // namespace

QString ConfigField::refusal(const QString &candidate) const {
    const QString v = candidate.trimmed();
    if (!choices.isEmpty()) {
        const QStringList picked = multiple ? v.split(',', Qt::SkipEmptyParts) : QStringList{v};
        for (const QString &one : picked) {
            if (!choices.contains(one.trimmed(), Qt::CaseInsensitive))
                return QObject::tr("%1 is not one of the values %2 takes.").arg(one.trimmed(), key);
        }
        if (picked.isEmpty() && !choices.contains(QString()))
            return QObject::tr("%1 needs a value.").arg(key);
    }
    if (!minimum.isEmpty() && !maximum.isEmpty()) {
        bool ok = false;
        const double n = v.toDouble(&ok);
        if (!ok || !std::isfinite(n) || (whole && v.contains('.')))
            return whole ? QObject::tr("%1 takes a whole number.").arg(key) : QObject::tr("%1 takes a number.").arg(key);
        if (n < minimum.toDouble() || n > maximum.toDouble())
            return QObject::tr("%1 goes from %2 to %3.").arg(key, minimum, maximum);
    }
    return {};
}

QStringList ConfigEditor::discoverConfigFiles(const GameEntry &game, const ProfileEntry &profile) {
    // Deployed files are links to the staged ones, so the same file turns up under both paths.
    // Users sometimes keep BepInEx/config on another drive via a symlink, so follow links freely here.
    QSet<QString> found, seen;
    auto add = [&](const QString &path) {
        const QFileInfo info(path);
        const QString real = info.canonicalFilePath();
        if (real.isEmpty() || !QFileInfo(real).isFile() || seen.contains(real))
            return;
        seen.insert(real);
        found.insert(info.absoluteFilePath());
    };
    auto scanDir = [&](const QString &dirPath) {
        if (dirPath.isEmpty() || !QDir(dirPath).exists())
            return;
        QDirIterator it(dirPath, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (isSupportedConfigExt(path))
                add(path);
        }
    };
    auto scanGameSub = [&](const QString &relative) {
        if (game.installPath.isEmpty())
            return;
        const QString resolved = game.installPath + "/" + Deployer::resolveCaseInsensitivePath(game.installPath, relative);
        scanDir(resolved);
    };

    // Standard config locations inside game root.
    scanGameSub(QStringLiteral("BepInEx/config"));
    scanGameSub(QStringLiteral("UserData"));
    scanGameSub(QStringLiteral("mods"));
    scanGameSub(QStringLiteral("Data/SKSE/Plugins"));
    scanGameSub(QStringLiteral("Data/F4SE/Plugins"));
    scanGameSub(QStringLiteral("Data/SFSE/Plugins"));
    if (QFileInfo::exists(game.installPath + "/doorstop_config.ini"))
        add(game.installPath + "/doorstop_config.ini");
    if (const QString win64 = Deployer::findUnrealWin64Dir(game.installPath); !win64.isEmpty())
        add(game.installPath + "/" + win64 + "/ue4ss/UE4SS-settings.ini");

    // Also include configs bundled inside staged mods of the active profile.
    for (const ModEntry &m : profile.mods) {
        if (!m.enabled || m.stagingPath.isEmpty())
            continue;
        scanDir(m.stagingPath + "/config");
        scanDir(m.stagingPath + "/BepInEx/config");
        scanDir(m.stagingPath + "/UserData");
        scanDir(m.stagingPath + "/Data/SKSE/Plugins");
        scanDir(m.stagingPath + "/Data/F4SE/Plugins");
        scanDir(m.stagingPath + "/Data/SFSE/Plugins");
    }

    QStringList list = found.values();
    auto isLoaders = [](const QString &path) {
        const QString name = QFileInfo(path).fileName();
        return name.compare("BepInEx.cfg", Qt::CaseInsensitive) == 0
               || name.compare("doorstop_config.ini", Qt::CaseInsensitive) == 0
               || name.compare("MelonPreferences.cfg", Qt::CaseInsensitive) == 0
               || name.compare("UE4SS-settings.ini", Qt::CaseInsensitive) == 0;
    };
    std::sort(list.begin(), list.end(), [&](const QString &a, const QString &b) {
        const bool loaderA = isLoaders(a), loaderB = isLoaders(b);
        return loaderA != loaderB ? loaderB : a < b;
    });
    return list;
}

QList<ConfigField> ConfigEditor::parseConfigFile(const QString &filePath) {
    QList<ConfigField> fields;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return fields;

    const QString fileName = QFileInfo(filePath).fileName();

    QString currentSection = QStringLiteral("General");
    QStringList pendingComments;
    QString settingTypeHint;
    QString defaultHint;
    QStringList choicesHint;
    bool multipleHint = false;
    QString minimumHint, maximumHint;
    static const QRegularExpression range(QStringLiteral("^Acceptable value range:\\s*From\\s+(\\S+)\\s+to\\s+(\\S+)\\s*$"),
                                          QRegularExpression::CaseInsensitiveOption);
    const auto forget = [&] {
        pendingComments.clear();
        settingTypeHint.clear();
        defaultHint.clear();
        choicesHint.clear();
        multipleHint = false;
        minimumHint.clear();
        maximumHint.clear();
    };

    // Line by line, and no further than what the window shows: mods can bring huge files.
    bool firstLine = true;
    while (!file.atEnd() && fields.size() < maxFields) {
        QByteArray rawLine = file.readLine();
        if (firstLine && rawLine.startsWith("\xEF\xBB\xBF"))
            rawLine.remove(0, 3);
        firstLine = false;
        const QString trimmed = decodePreservingBytes(rawLine, nullptr).trimmed();
        if (trimmed.isEmpty()) {
            forget();
            continue;
        }
        if (trimmed.startsWith("##")) {
            pendingComments << trimmed.mid(2).trimmed();
            continue;
        }
        if (trimmed.startsWith("#") || trimmed.startsWith(";")) {
            const QString comment = trimmed.mid(1).trimmed();
            if (comment.startsWith("Setting type:", Qt::CaseInsensitive))
                settingTypeHint = comment;
            else if (comment.startsWith("Default value:", Qt::CaseInsensitive))
                defaultHint = comment.mid(QStringLiteral("Default value:").size()).trimmed();
            else if (comment.startsWith("Acceptable values:", Qt::CaseInsensitive)) {
                choicesHint.clear();
                for (const QString &c : comment.mid(QStringLiteral("Acceptable values:").size()).split(','))
                    if (!c.trimmed().isEmpty() && choicesHint.size() < 1000)
                        choicesHint << c.trimmed();
            } else if (comment.startsWith("Multiple values can be set at the same time", Qt::CaseInsensitive))
                multipleHint = true;
            else if (const QRegularExpressionMatch m = range.match(comment); m.hasMatch()) {
                bool okMin = false, okMax = false;
                const double lo = m.captured(1).toDouble(&okMin), hi = m.captured(2).toDouble(&okMax);
                if (okMin && okMax && std::isfinite(lo) && std::isfinite(hi) && lo <= hi) {
                    minimumHint = m.captured(1);
                    maximumHint = m.captured(2);
                }
            } else if (!comment.isEmpty())
                pendingComments << comment;
            continue;
        }
        if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
            currentSection = trimmed.mid(1, trimmed.size() - 2).trimmed();
            forget();
            continue;
        }
        const int eq = trimmed.indexOf('=');
        if (eq > 0) {
            ConfigField f;
            f.filePath = filePath;
            f.fileName = fileName;
            f.section = currentSection;
            f.key = trimmed.left(eq).trimmed();
            f.value = trimmed.mid(eq + 1).trimmed();
            f.valueType = inferType(f.value, settingTypeHint);
            f.description = pendingComments.join(' ');
            f.defaultValue = defaultHint;
            static const QStringList wholeTypes = {"Int32", "Int64", "Int16", "UInt32", "UInt64", "UInt16", "Byte", "SByte"};
            const QString typeName = settingTypeHint.mid(QStringLiteral("Setting type:").size()).trimmed();
            f.whole = wholeTypes.contains(typeName, Qt::CaseInsensitive);
            if (f.valueType != "bool") {
                f.choices = choicesHint;
                f.multiple = multipleHint && !choicesHint.isEmpty();
                f.minimum = minimumHint;
                f.maximum = maximumHint;
            }
            fields.append(f);

            forget();
        }
    }
    return fields;
}

bool ConfigEditor::updateConfigValue(const QString &filePath,
                                     const QString &section,
                                     const QString &key,
                                     const QString &newValue,
                                     QString *error) {
    // Deployed settings are symlinks into staging: edit the real target so the symlink stays intact.
    const QFileInfo fi(filePath);
    const QString targetPath = fi.isSymLink() && !fi.canonicalFilePath().isEmpty() ? fi.canonicalFilePath() : filePath;
    if (QFileInfo(targetPath).size() > kMaxConfigBytes) {
        if (error)
            *error = QStringLiteral("Config file is too large to edit safely: ") + filePath;
        return false;
    }

    QString cleanValue = newValue;
    cleanValue.remove('\r').remove('\n');

    QFile file(targetPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Cannot open config file: ") + filePath;
        return false;
    }
    const QByteArray raw = file.readAll();
    file.close();

    const bool hasBom = raw.startsWith("\xEF\xBB\xBF");
    const QByteArray body = hasBom ? raw.mid(3) : raw;
    bool isUtf8 = true;
    const QString text = decodePreservingBytes(body, &isUtf8);

    // Split while preserving each line's own ending (\r\n, \n, or none on the final line).
    struct LineWithEnd {
        QString content;
        QString ending;
    };
    QList<LineWithEnd> lines;
    qsizetype pos = 0;
    while (pos < text.size()) {
        const qsizetype lf = text.indexOf('\n', pos);
        if (lf < 0) {
            lines.append({text.mid(pos), QString()});
            break;
        }
        if (lf > pos && text[lf - 1] == '\r')
            lines.append({text.mid(pos, lf - pos - 1), QStringLiteral("\r\n")});
        else
            lines.append({text.mid(pos, lf - pos), QStringLiteral("\n")});
        pos = lf + 1;
    }

    QString currentSection = QStringLiteral("General");
    bool updated = false;
    for (LineWithEnd &entry : lines) {
        const QString trimmed = entry.content.trimmed();
        if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
            currentSection = trimmed.mid(1, trimmed.size() - 2).trimmed();
            continue;
        }
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith(';'))
            continue;
        const int eq = entry.content.indexOf('=');
        if (eq > 0 && currentSection == section && entry.content.left(eq).trimmed() == key) {
            entry.content = entry.content.left(eq + 1) + " " + cleanValue;
            updated = true;
            break;
        }
    }

    if (!updated) {
        if (error)
            *error = QStringLiteral("Key '%1' not found in section [%2].").arg(key, section);
        return false;
    }

    QString rebuilt;
    rebuilt.reserve(text.size() + cleanValue.size() + 8);
    for (const LineWithEnd &entry : lines)
        rebuilt += entry.content + entry.ending;

    QByteArray outBytes = isUtf8 ? rebuilt.toUtf8() : rebuilt.toLatin1();
    if (hasBom)
        outBytes.prepend("\xEF\xBB\xBF");
    QSaveFile out(targetPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly) || out.write(outBytes) != outBytes.size()) {
        if (error)
            *error = QStringLiteral("Cannot save config file: ") + out.errorString();
        return false;
    }
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Atomic save failed: ") + out.errorString();
        return false;
    }
    return true;
}
