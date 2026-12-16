#pragma once

#include <QString>
#include <QStringList>

#include "gamediscovery.h"

class Cli {
public:
    static bool handles(const QStringList &arguments);
    static int run(const QStringList &arguments,
                   const DiscoveryPaths &paths = DiscoveryPaths::defaults(),
                   const QString &dataRoot = {});
};
