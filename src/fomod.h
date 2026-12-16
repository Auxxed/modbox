#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

struct FomodFileRule {
    QString source;
    QString destination;
    bool isFolder = false;
    int priority = 0;
};

struct FomodFlagRule {
    QString name;
    QString value;
};

struct FomodCondition {
    QString flag;
    QString value;
};

struct FomodConditionBlock {
    QString op = QStringLiteral("And"); // "And" or "Or"
    QList<FomodCondition> flags;
    QList<FomodConditionBlock> nested;

    bool isEmpty() const { return flags.isEmpty() && nested.isEmpty(); }
    bool evaluate(const QHash<QString, QString> &activeFlags) const;
};

struct FomodPlugin {
    QString name;
    QString description;
    QString imagePath; // Relative path inside FomodConfig::rootDir (or empty)
    QString type = QStringLiteral("Optional"); // Required, Recommended, Optional, NotUsable, CouldBeUsable
    QList<FomodFileRule> files;
    QList<FomodFlagRule> conditionFlags;
};

struct FomodGroup {
    QString name;
    QString type = QStringLiteral("SelectAny"); // SelectExactlyOne, SelectAtMostOne, SelectAtLeastOne, SelectAny, SelectAll
    QList<FomodPlugin> plugins;
};

struct FomodStep {
    QString name;
    FomodConditionBlock visible;
    QList<FomodGroup> groups;
};

struct FomodConditionalInstall {
    FomodConditionBlock condition;
    QList<FomodFileRule> files;
};

struct FomodConfig {
    QString moduleName;
    QString moduleAuthor;
    QString moduleVersion;
    QString moduleDescription;
    QString moduleImage; // Relative path inside rootDir
    QString rootDir;     // Directory containing fomod/
    QList<FomodFileRule> requiredFiles;
    QList<FomodStep> steps;
    QList<FomodConditionalInstall> conditionalInstalls;
};

class FomodInstaller {
    Q_DECLARE_TR_FUNCTIONS(FomodInstaller)

public:
    // Locates fomod/ModuleConfig.xml (case-insensitive) directly inside extractDir or one wrapper folder down.
    // Returns the absolute path to ModuleConfig.xml, or "" if not a FOMOD.
    static QString findModuleConfig(const QString &extractDir, QString *rootDirOut = nullptr);

    // Quick archive inspection without full extraction (checks listing for fomod/moduleconfig.xml).
    static bool archiveHasFomod(const QString &archivePath);

    // Parses fomod/ModuleConfig.xml (and optional fomod/info.xml) from extractDir.
    static bool parse(const QString &extractDir, FomodConfig *out, QString *error = nullptr);

    // Computes valid default selections [stepIndex][groupIndex] = set of selected plugin indices.
    static QList<QList<QSet<int>>> defaultSelections(const FomodConfig &config);

    // Saves/restores selections by step, group and option names so updates can pre-select prior choices.
    static QJsonObject serializeChoices(const FomodConfig &config, const QList<QList<QSet<int>>> &selections);
    static QList<QList<QSet<int>>> applySavedChoices(const FomodConfig &config, const QJsonObject &saved);

    // Evaluates flags produced by selected plugins across visible steps up to upToStepExclusive (-1 = all steps).
    static QHash<QString, QString> computeFlags(const FomodConfig &config,
                                                const QList<QList<QSet<int>>> &selections,
                                                int upToStepExclusive = -1);

    // Returns indices of steps visible under the current selections.
    static QList<int> visibleSteps(const FomodConfig &config, const QList<QList<QSet<int>>> &selections);

    // Validates group selection rules (SelectExactlyOne, SelectAtMostOne, SelectAtLeastOne, SelectAll, SelectAny).
    static bool isStepValid(const FomodStep &step, const QList<QSet<int>> &stepSelections, QString *reason = nullptr);

    // Resolves a relative image path safely inside config.rootDir; returns "" if missing or unsafe.
    static QString resolveImagePath(const FomodConfig &config, const QString &relativePath);

    // Assembles required, selected, and matching conditional files into outputDir safely.
    static bool assemble(const FomodConfig &config,
                         const QList<QList<QSet<int>>> &selections,
                         const QString &outputDir,
                         QString *error = nullptr);
};
