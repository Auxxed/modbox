#include "nexuscollection.h"

#include "deployer.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QVariantList>

QVariantMap NexusCollectionInfo::toVariantMap() const {
    QVariantList list;
    int optional = 0;
    for (const File &file : files) {
        list.append(QVariantMap{{"name", file.name}, {"author", file.author}, {"optional", file.optional}, {"elsewhere", !file.url.isEmpty()}});
        optional += file.optional;
    }
    return {
        {"valid", valid},
        {"name", name},
        {"domain", domain},
        {"size", size},
        {"requiredCount", int(files.size()) - optional},
        {"optionalCount", optional},
        {"files", list},
        {"notIncluded", notIncluded},
    };
}

NexusCollectionRef NexusCollection::parseUrl(const QString &urlOrText, const QString &fallbackDomain) {
    NexusCollectionRef ref;
    const QString trimmed = urlOrText.trimmed();
    if (trimmed.isEmpty())
        return ref;

    // Accept bare slug when fallbackDomain is known (e.g. "ab12cd").
    static const QRegularExpression bareSlug(QStringLiteral("^[a-z0-9]{4,32}$"), QRegularExpression::CaseInsensitiveOption);
    if (bareSlug.match(trimmed).hasMatch() && !fallbackDomain.trimmed().isEmpty()) {
        ref.domain = fallbackDomain.trimmed().toLower();
        ref.slug = trimmed.toLower();
        ref.valid = true;
        return ref;
    }

    QUrl u(trimmed);
    if (u.scheme().isEmpty() && trimmed.contains("nexusmods.com", Qt::CaseInsensitive))
        u = QUrl(QStringLiteral("https://") + trimmed);
    if (u.scheme() == "nxm") // nxm://<domain>/collections/<slug>/revisions/<N>
        u = QUrl("https://www.nexusmods.com/" + u.host() + u.path());
    static const QStringList hosts = {"next.nexusmods.com", "www.nexusmods.com", "nexusmods.com"};
    if ((u.scheme() != "https" && u.scheme() != "http") || !hosts.contains(u.host().toLower()))
        return ref;

    // /<domain>/collections/<slug>[/revisions/<N>], with /games in front on newer pages
    const QStringList parts = u.path().split('/', Qt::SkipEmptyParts);
    int idx = 0;
    if (!parts.isEmpty() && parts[0].compare("games", Qt::CaseInsensitive) == 0)
        idx = 1;
    if (parts.size() < idx + 3 || parts[idx + 1].compare("collections", Qt::CaseInsensitive) != 0)
        return ref;

    static const QRegularExpression safeToken(QStringLiteral("^[a-z0-9_-]{1,64}$"), QRegularExpression::CaseInsensitiveOption);
    const QString domain = parts[idx].toLower();
    const QString slug = parts[idx + 2];
    if (!safeToken.match(domain).hasMatch() || !safeToken.match(slug).hasMatch())
        return ref;

    int revision = 0;
    if (parts.size() >= idx + 5 && parts[idx + 3].compare("revisions", Qt::CaseInsensitive) == 0) {
        bool ok = false;
        const int rev = parts[idx + 4].toInt(&ok);
        if (ok && rev > 0)
            revision = rev;
    }

    ref.domain = domain;
    ref.slug = slug;
    ref.revision = revision;
    ref.valid = true;
    return ref;
}

QByteArray NexusCollection::question(const NexusCollectionRef &ref) {
    const QString revision = QStringLiteral("{ totalSize externalResources { name resourceType resourceUrl optional } "
                                            "modFiles { optional fileId file { name version mod { modId name author game { domainName } } } } }");
    const QString query = ref.revision > 0
        ? "query($slug: String!, $domain: String!, $revision: Int!) { collection(slug: $slug, domainName: $domain) { name } "
          "collectionRevision(slug: $slug, domainName: $domain, revision: $revision) " + revision + " }"
        : "query($slug: String!, $domain: String!) { collection(slug: $slug, domainName: $domain) { name latestPublishedRevision " + revision + " } }";
    QJsonObject variables{{"slug", ref.slug}, {"domain", ref.domain}};
    if (ref.revision > 0)
        variables.insert("revision", ref.revision);
    return QJsonDocument(QJsonObject{{"query", query}, {"variables", variables}}).toJson(QJsonDocument::Compact);
}

NexusCollectionInfo NexusCollection::readAnswer(const QByteArray &json, const NexusCollectionRef &ref) {
    static const QRegularExpression domain(QStringLiteral("^[a-z0-9]{1,64}$"));
    const QJsonObject data = QJsonDocument::fromJson(json).object().value("data").toObject(), collection = data.value("collection").toObject();
    const QJsonObject revision = (ref.revision > 0 ? data.value("collectionRevision") : collection.value("latestPublishedRevision")).toObject();
    // Other people wrote all of this, and it is shown on screen.
    const auto text = [](const QJsonValue &value) { return Deployer::plainText(value.toString(), 100); };
    NexusCollectionInfo info;
    info.name = text(collection.value("name"));
    if (info.name.isEmpty())
        info.name = ref.slug;
    info.domain = ref.domain;
    info.size = revision.value("totalSize").toVariant().toLongLong();
    for (const QJsonValue &v : revision.value("modFiles").toArray()) {
        const QJsonObject file = v.toObject().value("file").toObject(), mod = file.value("mod").toObject();
        const qint64 modId = mod.value("modId").toVariant().toLongLong(), fileId = v.toObject().value("fileId").toVariant().toLongLong();
        if (modId <= 0 || fileId <= 0)
            continue;
        NexusCollectionInfo::File entry;
        entry.modId = QString::number(modId);
        entry.fileId = QString::number(fileId);
        entry.domain = mod.value("game").toObject().value("domainName").toString(ref.domain);
        if (!domain.match(entry.domain).hasMatch())
            continue;
        const QString modName = text(mod.value("name")), fileName = text(file.value("name"));
        entry.name = modName.isEmpty() ? fileName : fileName.isEmpty() || fileName.contains(modName, Qt::CaseInsensitive) || modName.contains(fileName, Qt::CaseInsensitive)
                                                         ? modName : Deployer::plainText(modName + " (" + fileName + ")", 100);
        entry.version = text(file.value("version"));
        entry.author = text(mod.value("author"));
        entry.optional = v.toObject().value("optional").toBool();
        info.files.append(entry);
    }
    for (const QJsonValue &v : revision.value("externalResources").toArray()) {
        const QJsonObject resource = v.toObject();
        const QUrl url(resource.value("resourceUrl").toString());
        NexusCollectionInfo::File entry;
        entry.name = text(resource.value("name"));
        entry.optional = resource.value("optional").toBool();
        if (url.isValid() && url.scheme() == "https" && !url.host().isEmpty()) {
            entry.url = url.toString(QUrl::FullyEncoded);
            info.files.append(entry);
        } else {
            info.notIncluded << entry.name;
        }
    }
    info.valid = !info.files.isEmpty();
    return info;
}
