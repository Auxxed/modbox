#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "models.h"

class ConfigEditor {
public:
    // A mod can bring a file with any number of settings. The window shows this many; the rest
    // stay in the file, which is still saved whole.
    static constexpr int maxFields = 500;

    // Find editable config files (.cfg, .ini, .toml) inside the game's config folders and active staged mods.
    // The mod loader's own settings come last: players look for their mods'.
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
