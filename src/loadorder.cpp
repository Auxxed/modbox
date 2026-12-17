#include "loadorder.h"

#include "pathsafety.h"

#include "pluginfile.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <functional>

namespace {

// The words of LOOT's rules: plain, 'quoted', "quoted", &name before a value that is used again, and *name
// for that value.
class Words {
public:
    QString read(QString text) {
        text = text.trimmed();
        if (text.startsWith('*'))
            return m_named.value(text.mid(1).section(' ', 0, 0));
        QString name;
        if (text.startsWith('&')) {
            name = text.mid(1).section(' ', 0, 0);
            text = text.mid(name.size() + 1).trimmed();
        }
        if (const QChar quote = text.isEmpty() ? QChar() : text[0]; quote == '\'' || quote == '"') {
            QString value;
            for (qsizetype i = 1; i < text.size(); ++i) {
                if (text[i] == quote && !(quote == '\'' && text.mid(i + 1, 1) == "'"))
                    break;
                if (text[i] == quote || (quote == '"' && text[i] == '\\'))
                    ++i;
                value += text.mid(i, 1);
            }
            text = value;
        } else {
            text = text.section(" #", 0, 0).trimmed();
        }
        if (!name.isEmpty())
            m_named.insert(name, text);
        return text;
    }

    QStringList readList(const QString &text) { // [ 'a', 'b' ]
        QStringList list;
        QChar quote;
        qsizetype start = 1;
        for (qsizetype i = 1; i < text.size(); ++i) {
            if (!quote.isNull()) {
                if (text[i] == quote)
                    quote = QChar();
            } else if (text[i] == '\'' || text[i] == '"') {
                quote = text[i];
            } else if (text[i] == ',' || text[i] == ']') {
                if (const QString word = read(text.mid(start, i - start)); !word.isEmpty())
                    list << word;
                start = i + 1;
            }
        }
        return list;
    }

    void remember(const QString &name, const QString &value) { m_named.insert(name, value); }

private:
    QHash<QString, QString> m_named;
};

// Whether a 'quoted' text doesn't end here.
bool isOpen(const QString &text) {
    return QString(text).remove("''").count('\'') == 1 && text.size() < 20000;
}

// Puts each one after those it needs. Where that leaves a choice, the one with the lowest rank goes
// first, and then the one that was first already. In a circle, somebody has to go before what it needs.
QList<int> arrange(const QList<QSet<int>> &needs, const QList<int> &rank) {
    QList<int> order, left;
    for (int i = 0; i < needs.size(); ++i)
        left << i;
    std::stable_sort(left.begin(), left.end(), [&](int a, int b) { return rank[a] < rank[b]; });
    QSet<int> placed;
    while (!left.isEmpty()) {
        const auto ready = std::find_if(left.begin(), left.end(), [&](int i) { return std::all_of(needs[i].cbegin(), needs[i].cend(), [&](int one) { return placed.contains(one); }); });
        const int next = ready == left.end() ? left.first() : *ready;
        left.removeOne(next);
        placed.insert(next);
        order << next;
    }
    return order;
}

} // namespace

QString LoadOrder::lootRepoFor(const GameEntry &game) {
    if (game.loaderType != "CreationEngine")
        return {};
    const QString domain = game.nexusDomain.toLower();
    const QString app = game.appId;
    const QString title = game.title.toLower();
    if (app == "489830" || domain == "skyrimspecialedition" || title.contains("skyrim special") || title.contains("skyrim anniversary"))
        return QStringLiteral("skyrimse");
    if (app == "72850" || domain == "skyrim" || title == "the elder scrolls v: skyrim")
        return QStringLiteral("skyrim");
    if (app == "377160" || domain == "fallout4" || title.contains("fallout 4"))
        return QStringLiteral("fallout4");
    if (app == "22380" || domain == "newvegas" || title.contains("new vegas"))
        return QStringLiteral("falloutnv");
    if (app == "22300" || app == "22370" || domain == "fallout3" || title.contains("fallout 3"))
        return QStringLiteral("fallout3");
    if (app == "22330" || domain == "oblivion" || title.contains("oblivion"))
        return QStringLiteral("oblivion");
    if (app == "1716740" || domain == "starfield" || title.contains("starfield"))
        return QStringLiteral("starfield");
    return {};
}

QString LoadOrder::lootMasterlistUrl(const QString &repo, const QString &baseUrl) {
    if (repo.isEmpty())
        return {};
    const QString root = baseUrl.isEmpty() ? QStringLiteral("https://raw.githubusercontent.com/loot") : baseUrl;
    return QStringLiteral("%1/%2/v0.29/masterlist.yaml").arg(root, repo);
}

QString LoadOrder::cachedMasterlistPath(const QString &dataRoot, const QString &repo) {
    return childFile(dataRoot + "/cache", "loot-" + repo + ".yaml");
}

bool LoadOrder::takeRules(const QString &dataRoot, const QString &repo, const QByteArray &answer, LootMasterlist *rules) {
    const QString path = cachedMasterlistPath(dataRoot, repo);
    *rules = parseLootMasterlist(answer);
    if (rules->valid) {
        if (!path.isEmpty()) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QSaveFile out(path);
            out.setDirectWriteFallback(false);
            if (out.open(QIODevice::WriteOnly) && out.write(answer) == answer.size())
                out.commit();
        }
        return true;
    }
    QFile old(path);
    if (!path.isEmpty() && old.open(QIODevice::ReadOnly))
        *rules = parseLootMasterlist(old.readAll());
    return rules->valid;
}

bool LoadOrder::hasFreshRules(const QString &dataRoot, const QString &repo) {
    const QFileInfo file(cachedMasterlistPath(dataRoot, repo));
    return file.exists() && file.lastModified().secsTo(QDateTime::currentDateTime()) < 86400;
}

LootMasterlist LoadOrder::parseLootMasterlist(const QByteArray &text) {
    LootMasterlist rules;
    Words words;
    QStringList groups;
    QHash<QString, QStringList> groupAfter;
    enum { Nothing, Groups, Plugins } section = Nothing;
    LootPluginRule rule;
    QString name;
    QStringList *list = nullptr; // What the lines further in belong to
    qsizetype listIndent = 0;

    const auto finishEntry = [&] {
        if (!name.isEmpty() && section == Plugins) {
            static const QRegularExpression pattern(QStringLiteral(R"([:\\*?|])"));
            if (name.contains(pattern)) {
                const QRegularExpression names(QRegularExpression::anchoredPattern(name), QRegularExpression::CaseInsensitiveOption);
                if (names.isValid() && (!rule.group.isEmpty() || !rule.after.isEmpty() || !rule.incompatible.isEmpty()))
                    rules.patterns.append({names, rule});
            } else {
                LootPluginRule &known = rules.plugins[name.toLower()];
                known.after += rule.after;
                known.incompatible += rule.incompatible;
                if (!rule.group.isEmpty())
                    known.group = rule.group;
            }
        }
        name.clear();
        rule = {};
        list = nullptr;
    };
    const QStringList lines = QString::fromUtf8(text).split('\n');
    QString shared; // The name of something that several rules use, while its own lines are read
    for (qsizetype at = 0; at < lines.size(); ++at) {
        const QString &line = lines[at];
        QString rest = line.trimmed();
        if (rest.isEmpty() || rest.startsWith('#'))
            continue;
        qsizetype indent = 0;
        while (line[indent] == ' ')
            ++indent;
        if (indent == 0) {
            finishEntry();
            section = rest == "groups:" ? Groups : rest == "plugins:" ? Plugins : Nothing;
            continue;
        }
        while (rest.startsWith("- name: '") && at + 1 < lines.size() && isOpen(rest.mid(8)))
            rest += " " + lines[++at].trimmed(); // Long names go on in the next lines
        if (section == Nothing) {
            if (rest.startsWith("- ") && indent <= 2) {
                shared = rest.startsWith("- &") ? rest.mid(3) : QString();
                if (shared.contains(' '))
                    words.read(rest.mid(2));
            } else if (rest.startsWith("name:") && !shared.isEmpty()) {
                words.remember(shared, words.read(rest.mid(5)));
            } else if (rest.startsWith("condition:") && !shared.isEmpty()) {
                words.remember(shared, QString());
            }
            continue;
        }
        const bool isItem = rest.startsWith("- ");
        if (isItem && indent <= 2) {
            finishEntry();
            rest = rest.mid(2).trimmed();
            indent = 4;
        } else if (list && indent > listIndent) {
            if (isItem) {
                rest = rest.mid(2).trimmed();
                const QString item = words.read(rest.startsWith("name:") ? rest.mid(5) : rest).toLower();
                if (!item.isEmpty())
                    *list << item;
            } else if (rest.startsWith("name:")) {
                *list << words.read(rest.mid(5)).toLower();
            } else if (rest.startsWith("condition:") && list == &rule.incompatible && !list->isEmpty()) {
                list->removeLast(); // Only for some versions, and Modbox can't tell which this is
            }
            continue;
        }
        if (indent != 4)
            continue;
        const QString key = rest.section(':', 0, 0), value = rest.mid(key.size() + 1).trimmed();
        list = nullptr;
        if (key == "name") {
            name = words.read(value);
            if (section == Groups)
                groups << name.toLower();
        } else if (key == "group") {
            rule.group = words.read(value).toLower();
        } else if (key == "after" || (key == "inc" && section == Plugins)) {
            list = section == Groups ? &groupAfter[name.toLower()] : key == "inc" ? &rule.incompatible : &rule.after;
            listIndent = indent;
            for (const QString &item : value.startsWith('[') ? words.readList(value) : QStringList())
                *list << item.toLower();
        }
    }
    finishEntry();

    if (!groups.contains("default"))
        groups << QStringLiteral("default");
    QList<QSet<int>> needs(groups.size());
    for (int i = 0; i < groups.size(); ++i) {
        for (const QString &before : groupAfter.value(groups[i])) {
            if (const int at = int(groups.indexOf(before)); at >= 0 && at != i)
                needs[i].insert(at);
        }
    }
    const QList<int> order = arrange(needs, QList<int>(groups.size(), 0));
    for (int i = 0; i < order.size(); ++i)
        rules.groupRank.insert(groups[order[i]], i);
    rules.valid = !rules.plugins.isEmpty();
    return rules;
}

LootPluginRule LootMasterlist::ruleFor(const QString &plugin) const {
    LootPluginRule all = plugins.value(plugin);
    for (const auto &[names, rule] : patterns) {
        if (!names.match(plugin).hasMatch())
            continue;
        all.after += rule.after;
        all.incompatible += rule.incompatible;
        if (all.group.isEmpty())
            all.group = rule.group;
    }
    return all;
}

SortResult LoadOrder::sortProfileMods(const GameEntry &game, const ProfileEntry &profile, const LootMasterlist &rules) {
    QList<ModEntry> mods = profile.mods;
    std::stable_sort(mods.begin(), mods.end(), [](const ModEntry &a, const ModEntry &b) { return a.priority < b.priority; });
    SortResult out;
    const int usual = rules.groupRank.value(QStringLiteral("default"));
    QList<int> rank(mods.size(), usual);
    QList<QSet<int>> needs(mods.size());
    for (int i = 0; i < mods.size(); ++i) {
        for (int other = 0; other < mods.size(); ++other) {
            if (mods[i].needs(mods[other]))
                needs[i].insert(other);
        }
    }

    if (game.loaderType == "CreationEngine") {
        QHash<QString, int> ownerOf; // Plugin -> the mod it is in
        QList<QStringList> pluginsOf(mods.size());
        for (int i = 0; i < mods.size(); ++i) {
            if (!mods[i].enabled || mods[i].stagingPath.isEmpty())
                continue;
            for (QDirIterator it(mods[i].stagingPath, {"*.esm", "*.esp", "*.esl"}, QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
                pluginsOf[i] << it.next();
                ownerOf.insert(it.fileName().toLower(), i);
            }
        }
        QSet<QString> warned;
        for (int i = 0; i < mods.size(); ++i) {
            int earliest = -1;
            for (const QString &path : std::as_const(pluginsOf[i])) {
                const LootPluginRule rule = rules.ruleFor(QFileInfo(path).fileName().toLower());
                for (const QString &before : readPluginHeader(path).masters + rule.after) {
                    if (const int owner = ownerOf.value(before.toLower(), i); owner != i)
                        needs[i].insert(owner);
                }
                if (const int group = rules.groupRank.value(rule.group, -1); group >= 0)
                    earliest = earliest < 0 ? group : std::min(earliest, group);
                for (const QString &clash : rule.incompatible) {
                    const int owner = ownerOf.value(clash, i);
                    const QString pair = QString::number(std::min(i, owner)) + "+" + QString::number(std::max(i, owner));
                    if (owner == i || warned.contains(pair))
                        continue;
                    warned.insert(pair);
                    out.warnings << tr("%1 and %2 don't work together, so turn one of them off.").arg(mods[i].name, mods[owner].name);
                }
            }
            if (earliest >= 0)
                rank[i] = earliest;
        }
    }

    // When two mods bring the same file, the lower one wins. That stays the way the player has it, unless
    // the upper one can't work without the other.
    const std::function<bool(int, int, QSet<int> *)> goesAfter = [&](int one, int other, QSet<int> *seen) {
        if (needs[one].contains(other))
            return true;
        seen->insert(one);
        return std::any_of(needs[one].cbegin(), needs[one].cend(), [&](int next) { return !seen->contains(next) && goesAfter(next, other, seen); });
    };
    QHash<QString, int> lastWith; // File -> the lowest mod so far that brings it
    for (int i = 0; i < mods.size(); ++i) {
        if (!mods[i].enabled)
            continue;
        QSet<int> checked{i};
        for (const QString &file : std::as_const(mods[i].files)) {
            const int upper = lastWith.value(file.toLower(), i);
            lastWith.insert(file.toLower(), i);
            if (checked.contains(upper))
                continue;
            checked.insert(upper);
            if (QSet<int> seen; !goesAfter(upper, i, &seen))
                needs[i].insert(upper);
        }
    }

    const QList<int> order = arrange(needs, rank);
    for (int i = 0; i < order.size(); ++i) {
        out.orderedModIds << mods[order[i]].id;
        if (order[i] != i)
            ++out.movedCount;
    }
    return out;
}
