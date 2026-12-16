#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "models.h"

class ConfigEditor {
public:
    // Find editable config files (.cfg, .ini, .toml) inside the game's config folders and active staged mods.
    static QStringList discoverConfigFiles(const GameEntry &game, const ProfileEntry &profile);

    // Parse a BepInEx .cfg / INI file into structured fields (section, key, value, type, description).
    static QList<ConfigField> parseConfigFile(const QString &filePath);

    // Atomically update a single key inside a section while preserving comments and untouched lines.
    static bool updateConfigValue(const QString &filePath,
                                  const QString &section,
                                  const QString &key,
                                  const QString &newValue,
                                  QString *error = nullptr);
};
