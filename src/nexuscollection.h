#pragma once

#include <QList>
#include <QStringList>
#include <QVariantMap>

#include "models.h"

struct NexusCollectionRef {
    QString domain;
    QString slug;
    int revision = 0; // 0 = the newest one
    bool valid = false;
};

struct NexusCollectionInfo {
    struct File : WantedFile {
        QString author;
        bool optional = false;
    };
    QString name;
    QString domain;
    qint64 size = 0; // In bytes
    QList<File> files;       // The ones that aren't on Nexus Mods come last
    QStringList notIncluded; // What only the collection's own archive has, which Modbox can't read
    bool valid = false;

    QVariantMap toVariantMap() const;
};

class NexusCollection {
public:
    // Takes the address of a collection's page, or the link its button opens.
    static NexusCollectionRef parseUrl(const QString &text, const QString &fallbackDomain = {});

    // The question for Nexus, which it answers without an API key, and what it says.
    static QByteArray question(const NexusCollectionRef &ref);
    static NexusCollectionInfo readAnswer(const QByteArray &json, const NexusCollectionRef &ref);
};
