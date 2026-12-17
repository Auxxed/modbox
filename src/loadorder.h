#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QList>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "models.h"

// Names in here are in lower case.
struct LootPluginRule {
    QString group;
    QStringList after;
    QStringList incompatible;
};

struct LootMasterlist {
    QHash<QString, int> groupRank; // Plugins of a group with a lower number load earlier
    QHash<QString, LootPluginRule> plugins;
    QList<QPair<QRegularExpression, LootPluginRule>> patterns; // Rules for every plugin with such a name
    bool valid = false;

    LootPluginRule ruleFor(const QString &plugin) const;
};

struct SortResult {
    QStringList orderedModIds;
    int movedCount = 0;
    QStringList warnings;
};

// Sorts mods with the rules that the players of LOOT keep for Bethesda's games, and by what each mod needs.
class LoadOrder {
    Q_DECLARE_TR_FUNCTIONS(LoadOrder)

public:
    // The name of the game's rules at github.com/loot, or "" if it has none.
    static QString lootRepoFor(const GameEntry &game);
    static QString lootMasterlistUrl(const QString &repo, const QString &baseUrl = {});
    static QString cachedMasterlistPath(const QString &dataRoot, const QString &repo);
    static bool hasFreshRules(const QString &dataRoot, const QString &repo); // Less than a day old

    // Reads what was downloaded and keeps it. If it is nothing useful, the rules from the last time do,
    // and false means there are none of those either.
    static bool takeRules(const QString &dataRoot, const QString &repo, const QByteArray &answer, LootMasterlist *rules);
    static LootMasterlist parseLootMasterlist(const QByteArray &text);

    static SortResult sortProfileMods(const GameEntry &game, const ProfileEntry &profile, const LootMasterlist &rules = {});
};
