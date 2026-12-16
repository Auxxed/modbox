#include "configeditor.h"

#include "deployer.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

namespace {

bool isSupportedConfigExt(const QString &path) {
    const QString lower = path.toLower();
    return lower.endsWith(".cfg") || lower.endsWith(".ini") || lower.endsWith(".toml");
}

QString inferType(const QString &value, const QString &hintLine) {
    const QString lowerHint = hintLine.toLower();
    if (lowerHint.contains("boolean") || value.compare("true", Qt::CaseInsensitive) == 0
        || value.compare("false", Qt::CaseInsensitive) == 0) {
        return QStringLiteral("bool");
    }
    bool okDouble = false;
    value.toDouble(&okDouble);
    if (okDouble || lowerHint.contains("int32") || lowerHint.contains("single") || lowerHint.contains("double"))
        return QStringLiteral("number");
    return QStringLiteral("string");
}

} // namespace

QStringList ConfigEditor::discoverConfigFiles(const GameEntry &game, const ProfileEntry &profile) {
    // Deployed files are links to the staged ones, so the same file turns up under both paths.
    QSet<QString> found, seen;
    auto add = [&](const QString &path) {
        const QFileInfo info(path);
        const QString real = info.canonicalFilePath();
        if (real.isEmpty() || seen.contains(real))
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

    // Standard config locations inside game root.
    scanDir(game.installPath + "/BepInEx/config");
    scanDir(game.installPath + "/mods");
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
    }

    QStringList list = found.values();
    auto isLoaders = [](const QString &path) {
        const QString name = QFileInfo(path).fileName();
        return name.compare("BepInEx.cfg", Qt::CaseInsensitive) == 0 || name.compare("doorstop_config.ini", Qt::CaseInsensitive) == 0;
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

    // Line by line, and no further than what the window shows: mods can bring huge files.
    while (!file.atEnd() && fields.size() < maxFields) {
        const QString trimmed = QString::fromUtf8(file.readLine()).trimmed();
        if (trimmed.isEmpty()) {
            pendingComments.clear();
            settingTypeHint.clear();
            defaultHint.clear();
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
            else if (!comment.isEmpty())
                pendingComments << comment;
            continue;
        }
        if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
            currentSection = trimmed.mid(1, trimmed.size() - 2).trimmed();
            pendingComments.clear();
            settingTypeHint.clear();
            defaultHint.clear();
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
            fields.append(f);

            pendingComments.clear();
            settingTypeHint.clear();
            defaultHint.clear();
        }
    }
    return fields;
}

bool ConfigEditor::updateConfigValue(const QString &filePath,
                                     const QString &section,
                                     const QString &key,
                                     const QString &newValue,
                                     QString *error) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open config file: ") + filePath;
        return false;
    }
    QStringList lines = QString::fromUtf8(file.readAll()).split('\n');
    file.close();

    QString currentSection = QStringLiteral("General");
    bool updated = false;
    for (QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
            currentSection = trimmed.mid(1, trimmed.size() - 2).trimmed();
            continue;
        }
        if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith(';'))
            continue;
        const int eq = line.indexOf('=');
        if (eq > 0 && currentSection == section && line.left(eq).trimmed() == key) {
            line = line.left(eq + 1) + " " + newValue;
            updated = true;
            break;
        }
    }

    if (!updated) {
        if (error)
            *error = QStringLiteral("Key '%1' not found in section [%2].").arg(key, section);
        return false;
    }

    QSaveFile out(filePath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot save config file: ") + out.errorString();
        return false;
    }
    out.write(lines.join('\n').toUtf8());
    if (!out.commit()) {
        if (error)
            *error = QStringLiteral("Atomic save failed: ") + out.errorString();
        return false;
    }
    return true;
}
