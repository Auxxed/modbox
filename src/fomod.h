#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>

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

struct FomodFileCondition {
    QString file;  // As the game sees it, such as "Dawnguard.esm"
    QString state; // Active, Inactive or Missing
};

// How a file of the game or of another mod is doing: "Active", "Inactive" or "Missing".
using FomodFileState = std::function<QString(const QString &file)>;

struct FomodConditionBlock {
    QString op = QStringLiteral("And"); // "And" or "Or"
    QList<FomodCondition> flags;
    QList<FomodFileCondition> files;
    QList<FomodConditionBlock> nested;
    int assumed = 0; // Conditions about versions of the game or the mod manager, taken as met

    bool isEmpty() const { return flags.isEmpty() && files.isEmpty() && nested.isEmpty() && assumed == 0; }
    bool evaluate(const QHash<QString, QString> &activeFlags, const FomodFileState &fileState) const;
};

struct FomodTypeRule {
    FomodConditionBlock condition;
    QString type;
};

struct FomodPlugin {
    QString name;
    QString description;
    QString imagePath; // Relative path inside FomodConfig::rootDir (or empty)
    QString type = QStringLiteral("Optional"); // Required, Recommended, Optional, NotUsable, CouldBeUsable
    QList<FomodTypeRule> typeRules;            // The first one that holds replaces the type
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
    bool isParts = false; // Made by partsOf
    FomodFileState fileState; // Without one, every file counts as missing
};

class FomodInstaller {
    Q_DECLARE_TR_FUNCTIONS(FomodInstaller)

public:
    // Locates fomod/ModuleConfig.xml (case-insensitive) directly inside extractDir or one wrapper folder down.
    // Returns the absolute path to ModuleConfig.xml, or "" if not a FOMOD.
    static QString findModuleConfig(const QString &extractDir, QString *rootDirOut = nullptr);

    // The paths in an archive, without unpacking it. Empty if it can't be read.
    static QStringList listArchive(const QString &archivePath);
    static bool hasFomod(const QStringList &files); // fomod/ModuleConfig.xml, at most one folder down

    // Makes the folders of a mod that comes in parts into options. False if it is one whole.
    static bool partsOf(const QString &folder, const QString &kind, FomodConfig *out);

    // Parses fomod/ModuleConfig.xml (and optional fomod/info.xml) from extractDir.
    static bool parse(const QString &extractDir, FomodConfig *out, QString *error = nullptr);

    // Computes valid default selections [stepIndex][groupIndex] = set of selected plugin indices.
    static QList<QList<QSet<int>>> defaultSelections(const FomodConfig &config);

    // Saves/restores selections by step, group and option names so updates can pre-select prior choices.
    static QJsonObject serializeChoices(const FomodConfig &config, const QList<QList<QSet<int>>> &selections);
    static QList<QList<QSet<int>>> applySavedChoices(const FomodConfig &config, const QJsonObject &saved);

    // The choices are kept in the mod's own folder, in a file that never goes into the game.
    static QJsonObject savedChoices(const QString &stagingPath);
    static void saveChoices(const QString &stagingPath, const QJsonObject &choices);

    // What an option is right now, given the flags set so far and the files that are there.
    static QString typeOf(const FomodConfig &config, const FomodPlugin &plugin, const QHash<QString, QString> &flags);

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
    // `missing` gets the files that the installer names and the archive doesn't have.
    static bool assemble(const FomodConfig &config,
                         const QList<QList<QSet<int>>> &selections,
                         const QString &outputDir,
                         QString *error = nullptr,
                         QStringList *missing = nullptr);
};
