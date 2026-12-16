#include "fomod.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QStandardPaths>
#include <QXmlStreamReader>
#include <algorithm>

#include "deployer.h"

namespace {

constexpr qint64 kMaxFomodXmlBytes = 8 * 1024 * 1024;
constexpr int kMaxFomodDepth = 64; // Real ones need about 15; reading goes one call deeper per level
// The rules may copy a file to several places, but not fill the disk with it.
constexpr qint64 kCopyAllowance = 64 * 1024 * 1024;
constexpr qint64 kMaxCopies = 4;
constexpr int kMaxFiles = 200000;
constexpr qint64 kKeepFree = 1024LL * 1024 * 1024;

bool isType(const QString &type, QLatin1StringView wanted) {
    return type.compare(wanted, Qt::CaseInsensitive) == 0;
}

// Leaves the file at its start.
bool isTooDeep(QFile *file) {
    QXmlStreamReader xml(file);
    int depth = 0;
    while (!xml.atEnd() && depth <= kMaxFomodDepth) {
        const auto token = xml.readNext();
        depth += token == QXmlStreamReader::StartElement ? 1 : token == QXmlStreamReader::EndElement ? -1 : 0;
    }
    file->seek(0);
    return depth > kMaxFomodDepth;
}

QString normalizeRelPath(QString path) {
    path.replace('\\', '/');
    while (path.startsWith('/'))
        path.remove(0, 1);
    while (path.endsWith('/'))
        path.chop(1);
    if (path == ".")
        return {};
    return path;
}

bool isSafeRel(const QString &rel, bool allowEmpty) {
    if (rel.isEmpty())
        return allowEmpty;
    if (QDir::isAbsolutePath(rel))
        return false;
    const QString clean = QDir::cleanPath(rel);
    if (clean == ".." || clean.startsWith("../") || clean.contains("/../"))
        return false;
    // Reject Windows drive prefixes like "C:/..."
    if (clean.size() >= 2 && clean[1] == ':')
        return false;
    return true;
}

bool isInsideDir(const QString &candidatePath, const QString &rootDir) {
    const QString rootCanon = QFileInfo(rootDir).canonicalFilePath();
    const QString candCanon = QFileInfo(candidatePath).canonicalFilePath();
    if (rootCanon.isEmpty() || candCanon.isEmpty())
        return false;
    return candCanon == rootCanon || candCanon.startsWith(rootCanon + "/");
}

QString findChildCaseInsensitive(const QString &dirPath, const QString &name, bool wantDir) {
    const QDir dir(dirPath);
    if (!dir.exists())
        return {};
    const QDir::Filters filter = wantDir ? (QDir::Dirs | QDir::NoDotAndDotDot) : QDir::Files;
    for (const QString &entry : dir.entryList(filter)) {
        if (entry.compare(name, Qt::CaseInsensitive) == 0)
            return dir.filePath(entry);
    }
    return {};
}

QString findConfigDirectlyIn(const QString &dirPath) {
    const QString fomodDir = findChildCaseInsensitive(dirPath, QStringLiteral("fomod"), true);
    if (fomodDir.isEmpty())
        return {};
    return findChildCaseInsensitive(fomodDir, QStringLiteral("ModuleConfig.xml"), false);
}

QString attrCI(const QXmlStreamAttributes &attrs, QLatin1StringView name) {
    for (const QXmlStreamAttribute &a : attrs) {
        if (a.name().compare(name, Qt::CaseInsensitive) == 0)
            return a.value().toString();
    }
    return {};
}

void parseFileList(QXmlStreamReader &xml, QList<FomodFileRule> *out) {
    const QString container = xml.name().toString();
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement && xml.name().compare(container, Qt::CaseInsensitive) == 0)
            break;
        if (token != QXmlStreamReader::StartElement)
            continue;
        const bool isFile = xml.name().compare(QLatin1StringView("file"), Qt::CaseInsensitive) == 0;
        const bool isFolder = xml.name().compare(QLatin1StringView("folder"), Qt::CaseInsensitive) == 0;
        if (isFile || isFolder) {
            FomodFileRule rule;
            const auto attrs = xml.attributes();
            rule.source = normalizeRelPath(attrCI(attrs, QLatin1StringView("source")));
            const QString rawDest = attrCI(attrs, QLatin1StringView("destination"));
            // Per FOMOD spec: if destination attribute is omitted, it defaults to source; if explicitly "", it means root.
            const bool hasDestAttr = std::any_of(attrs.cbegin(), attrs.cend(), [](const QXmlStreamAttribute &a) {
                return a.name().compare(QLatin1StringView("destination"), Qt::CaseInsensitive) == 0;
            });
            const bool trailingSlash = rawDest.endsWith('/') || rawDest.endsWith('\\');
            rule.destination = hasDestAttr ? normalizeRelPath(rawDest) : rule.source;
            if (isFile && trailingSlash && !rule.destination.isEmpty())
                rule.destination += "/" + QFileInfo(rule.source).fileName();
            rule.isFolder = isFolder;
            rule.priority = attrCI(attrs, QLatin1StringView("priority")).toInt();
            if (!rule.source.isEmpty())
                out->append(rule);
            xml.skipCurrentElement();
        } else {
            xml.skipCurrentElement();
        }
    }
}

FomodConditionBlock parseDependencies(QXmlStreamReader &xml) {
    FomodConditionBlock block;
    const QString op = attrCI(xml.attributes(), QLatin1StringView("operator"));
    block.op = op.compare(QLatin1StringView("Or"), Qt::CaseInsensitive) == 0 ? QStringLiteral("Or") : QStringLiteral("And");
    const QString container = xml.name().toString();
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement && xml.name().compare(container, Qt::CaseInsensitive) == 0)
            break;
        if (token != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("flagDependency"), Qt::CaseInsensitive) == 0) {
            FomodCondition cond;
            cond.flag = attrCI(xml.attributes(), QLatin1StringView("flag"));
            cond.value = attrCI(xml.attributes(), QLatin1StringView("value"));
            if (!cond.flag.isEmpty())
                block.flags.append(cond);
            xml.skipCurrentElement();
        } else if (xml.name().compare(QLatin1StringView("fileDependency"), Qt::CaseInsensitive) == 0) {
            FomodFileCondition cond;
            cond.file = normalizeRelPath(attrCI(xml.attributes(), QLatin1StringView("file")));
            cond.state = attrCI(xml.attributes(), QLatin1StringView("state"));
            if (!cond.file.isEmpty())
                block.files.append(cond);
            xml.skipCurrentElement();
        } else if (xml.name().compare(QLatin1StringView("dependencies"), Qt::CaseInsensitive) == 0) {
            FomodConditionBlock child = parseDependencies(xml);
            if (!child.isEmpty())
                block.nested.append(child);
        } else {
            ++block.assumed;
            xml.skipCurrentElement();
        }
    }
    return block;
}

FomodPlugin parsePlugin(QXmlStreamReader &xml) {
    FomodPlugin plugin;
    plugin.name = Deployer::plainText(attrCI(xml.attributes(), QLatin1StringView("name")), 120);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("plugin"), Qt::CaseInsensitive) == 0)
            break;
        if (token != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("description"), Qt::CaseInsensitive) == 0) {
            plugin.description = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 1200);
        } else if (xml.name().compare(QLatin1StringView("image"), Qt::CaseInsensitive) == 0) {
            plugin.imagePath = normalizeRelPath(attrCI(xml.attributes(), QLatin1StringView("path")));
            xml.skipCurrentElement();
        } else if (xml.name().compare(QLatin1StringView("files"), Qt::CaseInsensitive) == 0) {
            parseFileList(xml, &plugin.files);
        } else if (xml.name().compare(QLatin1StringView("conditionFlags"), Qt::CaseInsensitive) == 0) {
            while (!xml.atEnd()) {
                const auto ft = xml.readNext();
                if (ft == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("conditionFlags"), Qt::CaseInsensitive) == 0)
                    break;
                if (ft != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("flag"), Qt::CaseInsensitive) == 0) {
                    FomodFlagRule fr;
                    fr.name = attrCI(xml.attributes(), QLatin1StringView("name"));
                    fr.value = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                    if (!fr.name.isEmpty())
                        plugin.conditionFlags.append(fr);
                } else {
                    xml.skipCurrentElement();
                }
            }
        } else if (xml.name().compare(QLatin1StringView("typeDescriptor"), Qt::CaseInsensitive) == 0) {
            while (!xml.atEnd()) {
                const auto tt = xml.readNext();
                if (tt == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("typeDescriptor"), Qt::CaseInsensitive) == 0)
                    break;
                if (tt != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("type"), Qt::CaseInsensitive) == 0) {
                    const QString t = attrCI(xml.attributes(), QLatin1StringView("name"));
                    if (!t.isEmpty())
                        plugin.type = t;
                    xml.skipCurrentElement();
                } else if (xml.name().compare(QLatin1StringView("dependencyType"), Qt::CaseInsensitive) == 0) {
                    while (!xml.atEnd()) {
                        const auto dt = xml.readNext();
                        if (dt == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("dependencyType"), Qt::CaseInsensitive) == 0)
                            break;
                        if (dt == QXmlStreamReader::StartElement && xml.name().compare(QLatin1StringView("defaultType"), Qt::CaseInsensitive) == 0) {
                            const QString t = attrCI(xml.attributes(), QLatin1StringView("name"));
                            if (!t.isEmpty())
                                plugin.type = t;
                            xml.skipCurrentElement();
                        } else if (dt == QXmlStreamReader::StartElement && xml.name().compare(QLatin1StringView("pattern"), Qt::CaseInsensitive) == 0) {
                            FomodTypeRule rule;
                            while (xml.readNextStartElement()) {
                                if (xml.name().compare(QLatin1StringView("dependencies"), Qt::CaseInsensitive) == 0) {
                                    rule.condition = parseDependencies(xml);
                                } else {
                                    if (xml.name().compare(QLatin1StringView("type"), Qt::CaseInsensitive) == 0)
                                        rule.type = attrCI(xml.attributes(), QLatin1StringView("name"));
                                    xml.skipCurrentElement();
                                }
                            }
                            if (!rule.type.isEmpty())
                                plugin.typeRules.append(rule);
                        } else if (dt == QXmlStreamReader::StartElement && xml.name().compare(QLatin1StringView("patterns"), Qt::CaseInsensitive) != 0) {
                            xml.skipCurrentElement();
                        }
                    }
                } else {
                    xml.skipCurrentElement();
                }
            }
        } else {
            xml.skipCurrentElement();
        }
    }
    if (plugin.name.isEmpty())
        plugin.name = FomodInstaller::tr("Option");
    return plugin;
}

template <typename T>
void applyOrder(QList<T> *items, const QString &order) {
    if (order.compare(QLatin1StringView("Ascending"), Qt::CaseInsensitive) == 0) {
        std::stable_sort(items->begin(), items->end(), [](const T &a, const T &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
    } else if (order.compare(QLatin1StringView("Descending"), Qt::CaseInsensitive) == 0) {
        std::stable_sort(items->begin(), items->end(), [](const T &a, const T &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) > 0;
        });
    }
}

FomodGroup parseGroup(QXmlStreamReader &xml) {
    FomodGroup group;
    group.name = Deployer::plainText(attrCI(xml.attributes(), QLatin1StringView("name")), 120);
    const QString type = attrCI(xml.attributes(), QLatin1StringView("type"));
    if (!type.isEmpty())
        group.type = type;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("group"), Qt::CaseInsensitive) == 0)
            break;
        if (token != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("plugins"), Qt::CaseInsensitive) == 0) {
            const QString order = attrCI(xml.attributes(), QLatin1StringView("order"));
            while (!xml.atEnd()) {
                const auto pt = xml.readNext();
                if (pt == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("plugins"), Qt::CaseInsensitive) == 0)
                    break;
                if (pt != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("plugin"), Qt::CaseInsensitive) == 0)
                    group.plugins.append(parsePlugin(xml));
                else
                    xml.skipCurrentElement();
            }
            applyOrder(&group.plugins, order);
        } else {
            xml.skipCurrentElement();
        }
    }
    return group;
}

FomodStep parseStep(QXmlStreamReader &xml) {
    FomodStep step;
    step.name = Deployer::plainText(attrCI(xml.attributes(), QLatin1StringView("name")), 120);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("installStep"), Qt::CaseInsensitive) == 0)
            break;
        if (token != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("visible"), Qt::CaseInsensitive) == 0) {
            step.visible = parseDependencies(xml);
        } else if (xml.name().compare(QLatin1StringView("optionalFileGroups"), Qt::CaseInsensitive) == 0) {
            const QString order = attrCI(xml.attributes(), QLatin1StringView("order"));
            while (!xml.atEnd()) {
                const auto gt = xml.readNext();
                if (gt == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("optionalFileGroups"), Qt::CaseInsensitive) == 0)
                    break;
                if (gt != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("group"), Qt::CaseInsensitive) == 0)
                    step.groups.append(parseGroup(xml));
                else
                    xml.skipCurrentElement();
            }
            applyOrder(&step.groups, order);
        } else {
            xml.skipCurrentElement();
        }
    }
    if (step.name.isEmpty())
        step.name = FomodInstaller::tr("Options");
    return step;
}

void readInfoXml(const QString &fomodDir, FomodConfig *out) {
    const QString infoPath = findChildCaseInsensitive(fomodDir, QStringLiteral("info.xml"), false);
    if (infoPath.isEmpty())
        return;
    QFile file(infoPath);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFomodXmlBytes || isTooDeep(&file))
        return;
    QXmlStreamReader xml(&file);
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("Name"), Qt::CaseInsensitive) == 0 && out->moduleName.isEmpty())
            out->moduleName = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 100);
        else if (xml.name().compare(QLatin1StringView("Author"), Qt::CaseInsensitive) == 0 && out->moduleAuthor.isEmpty())
            out->moduleAuthor = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 100);
        else if (xml.name().compare(QLatin1StringView("Version"), Qt::CaseInsensitive) == 0 && out->moduleVersion.isEmpty())
            out->moduleVersion = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 40);
        else if (xml.name().compare(QLatin1StringView("Description"), Qt::CaseInsensitive) == 0 && out->moduleDescription.isEmpty())
            out->moduleDescription = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 500);
    }
}

void addFlags(const FomodStep &step, const QList<QSet<int>> &chosen, QHash<QString, QString> *flags) {
    for (int g = 0; g < step.groups.size() && g < chosen.size(); ++g) {
        const FomodGroup &group = step.groups[g];
        for (int p = 0; p < group.plugins.size(); ++p) {
            if (!chosen[g].contains(p))
                continue;
            for (const FomodFlagRule &flag : group.plugins[p].conditionFlags)
                flags->insert(flag.name, flag.value);
        }
    }
}

bool copySingleFile(const QString &srcFile, const QString &dstFile, QString *error) {
    if (!QDir().mkpath(QFileInfo(dstFile).absolutePath())) {
        if (error)
            *error = FomodInstaller::tr("Couldn't prepare folder for %1.").arg(QFileInfo(dstFile).fileName());
        return false;
    }
    QFile::remove(dstFile);
    if (!QFile::copy(srcFile, dstFile)) {
        if (error)
            *error = FomodInstaller::tr("Couldn't copy %1.").arg(QFileInfo(srcFile).fileName());
        return false;
    }
    return true;
}

} // namespace

bool FomodConditionBlock::evaluate(const QHash<QString, QString> &activeFlags, const FomodFileState &fileState) const {
    if (isEmpty())
        return true;
    const bool isOr = op.compare(QLatin1StringView("Or"), Qt::CaseInsensitive) == 0;
    bool result = !isOr; // And starts true, Or starts false
    auto combine = [&](bool cond) {
        result = isOr ? (result || cond) : (result && cond);
    };
    for (const FomodCondition &c : flags) {
        const QString current = activeFlags.value(c.flag);
        combine(current.compare(c.value, Qt::CaseInsensitive) == 0);
    }
    for (const FomodFileCondition &c : files) {
        const QString now = fileState ? fileState(c.file) : QStringLiteral("Missing");
        combine(now.compare(c.state, Qt::CaseInsensitive) == 0);
    }
    if (assumed > 0)
        combine(true);
    for (const FomodConditionBlock &child : nested)
        combine(child.evaluate(activeFlags, fileState));
    return result;
}

QString FomodInstaller::findModuleConfig(const QString &extractDir, QString *rootDirOut) {
    if (extractDir.isEmpty() || !QDir(extractDir).exists())
        return {};
    if (const QString direct = findConfigDirectlyIn(extractDir); !direct.isEmpty()) {
        if (rootDirOut)
            *rootDirOut = QDir::cleanPath(extractDir);
        return direct;
    }
    // Many Nexus archives wrap everything inside a single top-level folder.
    const QDir dir(extractDir);
    const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
    if (entries.size() == 1 && entries.first().isDir()) {
        const QString nestedDir = entries.first().absoluteFilePath();
        if (const QString nested = findConfigDirectlyIn(nestedDir); !nested.isEmpty()) {
            if (rootDirOut)
                *rootDirOut = QDir::cleanPath(nestedDir);
            return nested;
        }
    }
    return {};
}

bool FomodInstaller::archiveHasFomod(const QString &archivePath) {
    const QFileInfo fi(archivePath);
    if (!fi.isFile())
        return false;
    const QString lower = fi.fileName().toLower();
    const bool isArchive = lower.endsWith(".zip") || lower.endsWith(".7z") || lower.endsWith(".rar")
                           || lower.endsWith(".tar.gz") || lower.endsWith(".tgz")
                           || lower.endsWith(".tar.xz") || lower.endsWith(".tar.zst") || lower.endsWith(".tar");
    if (!isArchive)
        return false;

    auto listContainsFomod = [](const QByteArray &output) {
        const QList<QByteArray> lines = output.split('\n');
        for (QByteArray line : lines) {
            line = line.trimmed().replace('\\', '/').toLower();
            if (line.endsWith("fomod/moduleconfig.xml")) {
                // Only allow at root or one wrapper folder down.
                const QByteArray prefix = line.left(line.size() - qsizetype(sizeof("fomod/moduleconfig.xml") - 1));
                if (prefix.isEmpty() || prefix.count('/') <= 1)
                    return true;
            }
        }
        return false;
    };

    auto runList = [&](const QString &program, const QStringList &args) -> std::pair<bool, QByteArray> {
        if (QStandardPaths::findExecutable(program).isEmpty())
            return {false, {}};
        QProcess proc;
        proc.setStandardInputFile(QProcess::nullDevice());
        proc.setStandardErrorFile(QProcess::nullDevice());
        proc.start(program, args);
        if (!proc.waitForStarted(3000) || !proc.waitForFinished(10000)) {
            proc.kill();
            proc.waitForFinished();
            return {false, {}};
        }
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
            return {false, {}};
        return {true, proc.readAllStandardOutput()};
    };

    const bool sevenZipFirst = lower.endsWith(".7z") || lower.endsWith(".rar");
    auto [ok, out] = sevenZipFirst
                         ? runList(QStringLiteral("7z"), {"l", "-ba", "-slt", archivePath})
                         : runList(QStringLiteral("bsdtar"), {"-tf", archivePath});
    if (!ok) {
        std::tie(ok, out) = sevenZipFirst
                                ? runList(QStringLiteral("bsdtar"), {"-tf", archivePath})
                                : runList(QStringLiteral("unzip"), {"-Z1", archivePath});
    }
    if (!ok)
        return false;
    // Handle `7z l -ba -slt` ("Path = fomod/ModuleConfig.xml") as well as plain line listings.
    if (out.contains("Path = ")) {
        for (const QByteArray &raw : out.split('\n')) {
            if (raw.startsWith("Path = ") && listContainsFomod(raw.mid(7)))
                return true;
        }
        return false;
    }
    return listContainsFomod(out);
}

bool FomodInstaller::parse(const QString &extractDir, FomodConfig *out, QString *error) {
    if (!out)
        return false;
    *out = FomodConfig{};

    QString rootDir;
    const QString configPath = findModuleConfig(extractDir, &rootDir);
    if (configPath.isEmpty()) {
        if (error)
            *error = tr("This mod has no options to choose from.");
        return false;
    }
    out->rootDir = rootDir;

    QFile file(configPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("Couldn't open this mod's options.");
        return false;
    }
    if (file.size() > kMaxFomodXmlBytes || isTooDeep(&file)) {
        if (error)
            *error = tr("This mod's list of options is too large to read safely.");
        return false;
    }

    QXmlStreamReader xml(&file);
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement)
            continue;
        if (xml.name().compare(QLatin1StringView("moduleName"), Qt::CaseInsensitive) == 0) {
            out->moduleName = Deployer::plainText(xml.readElementText(QXmlStreamReader::IncludeChildElements), 100);
        } else if (xml.name().compare(QLatin1StringView("moduleImage"), Qt::CaseInsensitive) == 0) {
            out->moduleImage = normalizeRelPath(attrCI(xml.attributes(), QLatin1StringView("path")));
            xml.skipCurrentElement();
        } else if (xml.name().compare(QLatin1StringView("requiredInstallFiles"), Qt::CaseInsensitive) == 0) {
            parseFileList(xml, &out->requiredFiles);
        } else if (xml.name().compare(QLatin1StringView("installSteps"), Qt::CaseInsensitive) == 0) {
            const QString order = attrCI(xml.attributes(), QLatin1StringView("order"));
            while (!xml.atEnd()) {
                const auto st = xml.readNext();
                if (st == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("installSteps"), Qt::CaseInsensitive) == 0)
                    break;
                if (st != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("installStep"), Qt::CaseInsensitive) == 0)
                    out->steps.append(parseStep(xml));
                else
                    xml.skipCurrentElement();
            }
            applyOrder(&out->steps, order);
        } else if (xml.name().compare(QLatin1StringView("conditionalFileInstalls"), Qt::CaseInsensitive) == 0) {
            while (!xml.atEnd()) {
                const auto ct = xml.readNext();
                if (ct == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("conditionalFileInstalls"), Qt::CaseInsensitive) == 0)
                    break;
                if (ct != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name().compare(QLatin1StringView("pattern"), Qt::CaseInsensitive) == 0) {
                    FomodConditionalInstall ci;
                    while (!xml.atEnd()) {
                        const auto pt = xml.readNext();
                        if (pt == QXmlStreamReader::EndElement && xml.name().compare(QLatin1StringView("pattern"), Qt::CaseInsensitive) == 0)
                            break;
                        if (pt != QXmlStreamReader::StartElement)
                            continue;
                        if (xml.name().compare(QLatin1StringView("dependencies"), Qt::CaseInsensitive) == 0)
                            ci.condition = parseDependencies(xml);
                        else if (xml.name().compare(QLatin1StringView("files"), Qt::CaseInsensitive) == 0)
                            parseFileList(xml, &ci.files);
                        else
                            xml.skipCurrentElement();
                    }
                    if (!ci.files.isEmpty())
                        out->conditionalInstalls.append(ci);
                }
            }
        }
    }

    if (xml.hasError()) {
        if (error)
            *error = tr("Couldn't read this mod's options: %1").arg(xml.errorString());
        return false;
    }

    readInfoXml(QFileInfo(configPath).absolutePath(), out);
    return true;
}

QString FomodInstaller::typeOf(const FomodConfig &config, const FomodPlugin &plugin, const QHash<QString, QString> &flags) {
    for (const FomodTypeRule &rule : plugin.typeRules) {
        if (rule.condition.evaluate(flags, config.fileState))
            return rule.type;
    }
    return plugin.type;
}

QList<QList<QSet<int>>> FomodInstaller::defaultSelections(const FomodConfig &config) {
    QList<QList<QSet<int>>> selections;
    selections.reserve(config.steps.size());
    QHash<QString, QString> flags; // What the choices so far add up to
    for (const FomodStep &step : config.steps) {
        QList<QSet<int>> stepSel;
        stepSel.reserve(step.groups.size());
        for (const FomodGroup &group : step.groups) {
            QSet<int> chosen;
            int firstUsable = -1;
            for (int i = 0; i < group.plugins.size(); ++i) {
                const QString type = typeOf(config, group.plugins[i], flags);
                const bool wanted = isType(type, QLatin1StringView("Required")) || isType(type, QLatin1StringView("Recommended"));
                if (firstUsable < 0 && !isType(type, QLatin1StringView("NotUsable")))
                    firstUsable = i;
                const bool onlyOne = isType(group.type, QLatin1StringView("SelectExactlyOne")) || isType(group.type, QLatin1StringView("SelectAtMostOne"));
                if (isType(group.type, QLatin1StringView("SelectAll")) || (wanted && !(onlyOne && !chosen.isEmpty())))
                    chosen.insert(i);
            }
            const bool needsOne = isType(group.type, QLatin1StringView("SelectExactlyOne")) || isType(group.type, QLatin1StringView("SelectAtLeastOne"));
            if (needsOne && chosen.isEmpty() && !group.plugins.isEmpty())
                chosen.insert(std::max(firstUsable, 0));
            stepSel.append(chosen);
        }
        if (step.visible.evaluate(flags, config.fileState))
            addFlags(step, stepSel, &flags);
        selections.append(stepSel);
    }
    return selections;
}

QJsonObject FomodInstaller::savedChoices(const QString &stagingPath) {
    QFile saved(stagingPath + "/.modbox-fomod.json");
    return saved.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(saved.read(kMaxFomodXmlBytes)).object() : QJsonObject();
}

void FomodInstaller::saveChoices(const QString &stagingPath, const QJsonObject &choices) {
    QSaveFile saved(stagingPath + "/.modbox-fomod.json");
    saved.setDirectWriteFallback(false);
    if (saved.open(QIODevice::WriteOnly)) {
        saved.write(QJsonDocument(choices).toJson(QJsonDocument::Compact));
        saved.commit();
    }
}

QJsonObject FomodInstaller::serializeChoices(const FomodConfig &config, const QList<QList<QSet<int>>> &selections) {
    QJsonObject stepsObj;
    for (int s = 0; s < config.steps.size() && s < selections.size(); ++s) {
        const FomodStep &step = config.steps[s];
        QJsonObject groupsObj;
        for (int g = 0; g < step.groups.size() && g < selections[s].size(); ++g) {
            const FomodGroup &group = step.groups[g];
            QJsonArray chosenNames;
            for (int p = 0; p < group.plugins.size(); ++p) {
                if (selections[s][g].contains(p))
                    chosenNames.append(group.plugins[p].name);
            }
            groupsObj.insert(group.name, chosenNames);
        }
        stepsObj.insert(step.name, groupsObj);
    }
    return stepsObj;
}

QList<QList<QSet<int>>> FomodInstaller::applySavedChoices(const FomodConfig &config, const QJsonObject &saved) {
    QList<QList<QSet<int>>> selections = defaultSelections(config);
    if (saved.isEmpty())
        return selections;
    QHash<QString, QString> flags;
    for (int s = 0; s < config.steps.size() && s < selections.size(); ++s) {
        const FomodStep &step = config.steps[s];
        const auto passOnFlags = qScopeGuard([&] {
            if (step.visible.evaluate(flags, config.fileState))
                addFlags(step, selections[s], &flags);
        });
        if (!saved.contains(step.name) || !saved.value(step.name).isObject())
            continue;
        const QJsonObject groupsObj = saved.value(step.name).toObject();
        for (int g = 0; g < step.groups.size() && g < selections[s].size(); ++g) {
            const FomodGroup &group = step.groups[g];
            if (!groupsObj.contains(group.name) || !groupsObj.value(group.name).isArray())
                continue;
            QSet<QString> wanted;
            for (const QJsonValue &v : groupsObj.value(group.name).toArray())
                wanted.insert(v.toString());

            const bool any = isType(group.type, QLatin1StringView("SelectAny")) || isType(group.type, QLatin1StringView("SelectAtLeastOne"));
            QSet<int> matched;
            for (int p = 0; p < group.plugins.size(); ++p) {
                const QString type = typeOf(config, group.plugins[p], flags);
                if ((wanted.contains(group.plugins[p].name) && !isType(type, QLatin1StringView("NotUsable")))
                    || (any && isType(type, QLatin1StringView("Required"))))
                    matched.insert(p);
            }
            // Enforce group rules; if saved choices no longer satisfy the rule (e.g., option renamed in update), keep defaults.
            const QString &gt = group.type;
            if (gt.compare(QLatin1StringView("SelectAll"), Qt::CaseInsensitive) == 0)
                continue;
            if (gt.compare(QLatin1StringView("SelectExactlyOne"), Qt::CaseInsensitive) == 0 && matched.size() != 1)
                continue;
            if (gt.compare(QLatin1StringView("SelectAtMostOne"), Qt::CaseInsensitive) == 0 && matched.size() > 1)
                continue;
            if (gt.compare(QLatin1StringView("SelectAtLeastOne"), Qt::CaseInsensitive) == 0 && matched.isEmpty())
                continue;
            selections[s][g] = matched;
        }
    }
    return selections;
}

QHash<QString, QString> FomodInstaller::computeFlags(const FomodConfig &config,
                                                     const QList<QList<QSet<int>>> &selections,
                                                     int upToStepExclusive) {
    QHash<QString, QString> flags;
    const int limit = upToStepExclusive < 0 ? config.steps.size() : std::min<int>(upToStepExclusive, config.steps.size());
    for (int s = 0; s < limit; ++s) {
        const FomodStep &step = config.steps[s];
        if (!step.visible.evaluate(flags, config.fileState))
            continue;
        if (s >= selections.size())
            continue;
        addFlags(step, selections[s], &flags);
    }
    return flags;
}

QList<int> FomodInstaller::visibleSteps(const FomodConfig &config, const QList<QList<QSet<int>>> &selections) {
    QList<int> out;
    QHash<QString, QString> flags;
    for (int s = 0; s < config.steps.size(); ++s) {
        const FomodStep &step = config.steps[s];
        if (!step.visible.evaluate(flags, config.fileState))
            continue;
        out.append(s);
        if (s >= selections.size())
            continue;
        addFlags(step, selections[s], &flags);
    }
    return out;
}

bool FomodInstaller::isStepValid(const FomodStep &step, const QList<QSet<int>> &stepSelections, QString *reason) {
    for (int g = 0; g < step.groups.size(); ++g) {
        const FomodGroup &group = step.groups[g];
        if (group.plugins.isEmpty())
            continue;
        const QSet<int> chosen = g < stepSelections.size() ? stepSelections[g] : QSet<int>{};
        int count = 0;
        for (int idx : chosen) {
            if (idx >= 0 && idx < group.plugins.size())
                ++count;
        }
        const QString &gt = group.type;
        if (gt.compare(QLatin1StringView("SelectExactlyOne"), Qt::CaseInsensitive) == 0 && count != 1) {
            if (reason)
                *reason = tr("Pick one option in \"%1\".").arg(group.name);
            return false;
        }
        if (gt.compare(QLatin1StringView("SelectAtMostOne"), Qt::CaseInsensitive) == 0 && count > 1) {
            if (reason)
                *reason = tr("Pick at most one option in \"%1\".").arg(group.name);
            return false;
        }
        if (gt.compare(QLatin1StringView("SelectAtLeastOne"), Qt::CaseInsensitive) == 0 && count < 1) {
            if (reason)
                *reason = tr("Pick at least one option in \"%1\".").arg(group.name);
            return false;
        }
        if (gt.compare(QLatin1StringView("SelectAll"), Qt::CaseInsensitive) == 0 && count < group.plugins.size()) {
            if (reason)
                *reason = tr("All options in \"%1\" are required.").arg(group.name);
            return false;
        }
    }
    return true;
}

QString FomodInstaller::resolveImagePath(const FomodConfig &config, const QString &relativePath) {
    const QString norm = normalizeRelPath(relativePath);
    if (norm.isEmpty() || !isSafeRel(norm, false) || config.rootDir.isEmpty())
        return {};
    const QString resolved = config.rootDir + "/" + Deployer::resolveCaseInsensitivePath(config.rootDir, norm);
    const QFileInfo fi(resolved);
    if (!fi.isFile() || fi.isSymLink() || !isInsideDir(resolved, config.rootDir))
        return {};
    return fi.canonicalFilePath();
}

bool FomodInstaller::assemble(const FomodConfig &config,
                              const QList<QList<QSet<int>>> &selections,
                              const QString &outputDir,
                              QString *error,
                              QStringList *missing) {
    if (config.rootDir.isEmpty() || !QDir(config.rootDir).exists()) {
        if (error)
            *error = tr("Couldn't find the extracted mod files.");
        return false;
    }
    if (!QDir().mkpath(outputDir)) {
        if (error)
            *error = tr("Couldn't prepare the mod output folder.");
        return false;
    }

    QList<FomodFileRule> rules = config.requiredFiles;
    const QList<int> visible = visibleSteps(config, selections);
    for (int s : visible) {
        const FomodStep &step = config.steps[s];
        if (s >= selections.size())
            continue;
        for (int g = 0; g < step.groups.size() && g < selections[s].size(); ++g) {
            const FomodGroup &group = step.groups[g];
            const QSet<int> &chosen = selections[s][g];
            for (int p = 0; p < group.plugins.size(); ++p) {
                if (chosen.contains(p))
                    rules.append(group.plugins[p].files);
            }
        }
    }

    const QHash<QString, QString> flags = computeFlags(config, selections);
    for (const FomodConditionalInstall &ci : config.conditionalInstalls) {
        if (ci.condition.evaluate(flags, config.fileState))
            rules.append(ci.files);
    }

    std::stable_sort(rules.begin(), rules.end(), [](const FomodFileRule &a, const FomodFileRule &b) {
        return a.priority < b.priority;
    });

    const QString outCanon = QFileInfo(outputDir).canonicalFilePath();
    qint64 allowed = kCopyAllowance;
    for (QDirIterator it(config.rootDir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();)
        allowed += kMaxCopies * it.nextFileInfo().size();

    // Windows doesn't tell "Meshes" from "meshes", so a file replaces the one it would replace there.
    QHash<QString, QString> spelling;
    const auto place = [&](const QString &rel) {
        QString wanted, actual;
        for (const QString &part : rel.split('/', Qt::SkipEmptyParts)) {
            wanted += "/" + part.toLower();
            auto known = spelling.constFind(wanted);
            if (known == spelling.cend())
                known = spelling.insert(wanted, actual + "/" + part);
            actual = known.value();
        }
        return outCanon + actual;
    };

    int filesCopied = 0;
    qint64 bytesCopied = 0;
    const auto copy = [&](const QString &from, const QString &rel) {
        const qint64 size = QFileInfo(from).size();
        bytesCopied += size;
        const bool tooMuch = ++filesCopied > kMaxFiles || bytesCopied > allowed;
        if (tooMuch || (bytesCopied > kCopyAllowance && QStorageInfo(outCanon).bytesAvailable() - size < kKeepFree)) {
            if (error)
                *error = tooMuch ? tr("%1 unpacks to far more than it should, so Modbox stopped.").arg(config.moduleName)
                                 : tr("There isn't enough free space on the disk to unpack %1.").arg(config.moduleName);
            return false;
        }
        return copySingleFile(from, place(rel), error);
    };
    for (const FomodFileRule &rule : rules) {
        if (!isSafeRel(rule.source, false) || !isSafeRel(rule.destination, true))
            continue;
        const QString resolvedSource = config.rootDir + "/" + Deployer::resolveCaseInsensitivePath(config.rootDir, rule.source);
        const QFileInfo srcInfo(resolvedSource);
        if (!srcInfo.exists()) {
            if (missing)
                missing->append(Deployer::plainText(rule.source, 120));
            continue;
        }
        if (srcInfo.isSymLink() || !isInsideDir(resolvedSource, config.rootDir))
            continue;

        const QString into = rule.destination.isEmpty() ? QString() : QDir::cleanPath(rule.destination) + "/";
        if (srcInfo.isDir()) {
            QStringList inside;
            for (QDirIterator it(resolvedSource, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();)
                inside << it.next();
            inside.sort();
            for (const QString &filePath : std::as_const(inside)) {
                if (QFileInfo(filePath).isSymLink() || !isInsideDir(filePath, config.rootDir))
                    continue;
                const QString rel = QDir(resolvedSource).relativeFilePath(filePath);
                if (isSafeRel(rel, false) && !copy(filePath, into + rel))
                    return false;
            }
        } else if (srcInfo.isFile() && !copy(resolvedSource, into.isEmpty() ? srcInfo.fileName() : into.chopped(1))) {
            return false;
        }
    }

    if (filesCopied == 0) {
        if (error)
            *error = tr("None of the chosen options had files to install.");
        return false;
    }
    return true;
}
