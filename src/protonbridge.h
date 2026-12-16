#pragma once

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include "models.h"

class ProtonBridge {
    Q_DECLARE_TR_FUNCTIONS(ProtonBridge)

public:
    // Inspect a game and its active profile to detect DLL overrides, Proton prefix state,
    // Steam launch options, and wrapper script readiness.
    static ProtonReport inspect(const GameEntry &game,
                                const ProfileEntry &profile,
                                const QString &stateRoot,
                                const QString &steamUserDataRoot = {});

    // Inspect a list of relative deployed file paths for known Windows DLL injectors.
    static QStringList detectDllOverridesFromFiles(const QStringList &relativeFiles, const QString &loaderType);

    // "DInput8.dll" or "dinput8=native" as "dinput8=n,b" / "dinput8=n"; "" when it isn't a plain DLL
    // name and load order. Overrides come in with shared packs and end up in the registry, a shell
    // script and the launch option people paste into Steam, so nothing else may get through.
    static QString normalizeOverride(const QString &raw);

    // Format WINEDLLOVERRIDES string from normalized entries like "winhttp=n,b".
    static QString formatWineDllOverrides(const QStringList &overrides);

    // Atomically write/update [Software\\Wine\\DllOverrides] inside user.reg. What was there
    // before is kept in modbox-overrides.json next to it, because Wine drops comments whenever
    // it rewrites the registry, so reverting to Vanilla puts the user's own keys back. Games that
    // share a prefix are told apart by id: reverting one leaves the others wired. `formerly` is what
    // the game had wired before, which tells its entries from the ones early versions left unnamed.
    static bool patchUserReg(const QString &userRegPath, const QString &gameId, const QStringList &overrides, QString *error = nullptr, const QStringList &formerly = {});
    static bool unpatchUserReg(const QString &userRegPath, const QString &gameId, QString *error = nullptr, const QStringList &formerly = {});
    static bool isUserRegPatched(const QString &userRegPath, const QStringList &expectedOverrides);

    // Generate an executable modbox-launch.sh wrapper script for Steam Launch Options or direct run.
    static bool writeLaunchWrapper(const QString &wrapperPath,
                                   const GameEntry &game,
                                   const QStringList &overrides,
                                   QString *error = nullptr);

    // Read current Steam LaunchOptions for an appId from userdata/*/config/localconfig.vdf.
    static QString readSteamLaunchOptions(const QString &steamUserDataRoot, const QString &appId);
};
