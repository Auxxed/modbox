#pragma once

#include <QString>
#include <QStringList>

// The other plugins that a .esp, .esm or .esl for Oblivion, Fallout, Skyrim or Starfield needs, as it
// names them itself. The game stops at the start when one of them isn't there.
QStringList pluginMasters(const QString &path);
