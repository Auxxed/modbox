#pragma once

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTemporaryDir>
#include <memory>

#include "deployer.h"
#include "models.h"
#include "storeclient.h"

class QTcpSocket;

// One mod a pack lists, with nothing left in it that only made sense on the sender's PC.
struct PackMod {
    ModEntry mod;       // id, name, author, version, source, sourceRef, description, dependencies, enabled
    QString bundledDir; // Its files in the extracted pack; empty when it has to be downloaded
    StorePackage pkg;   // Where to download it, when it isn't bundled
};

// A pack read from a file or profile code. Nothing is installed yet.
struct PackContents {
    QString profileName;
    QString community;               // Thunderstore community it was made for; empty when it doesn't say
    QString gameTitle;               // Modbox packs also name the game
    QString gameAppId;
    QList<PackMod> mods;             // In load order
    QStringList unavailable;         // Mods it lists that can't be installed from it, by name
    QStringList dllOverrides;
    QMap<QString, QString> settings; // Path in the game folder -> extracted file
    int skippedFiles = 0;            // Other files next to the settings, which are never installed
    std::shared_ptr<QTemporaryDir> files;
};

struct PackInstall {
    QString profileName;
    int installed = 0;
    QStringList failed;       // Names
    QList<PackMod> downloads; // Still to be fetched, then passed to installDownloaded()
};

class PackSync : public QObject {
    Q_OBJECT

public:
    explicit PackSync(QObject *parent = nullptr);
    ~PackSync() override;

    static QString defaultThunderstoreUrl() { return QStringLiteral("https://thunderstore.io"); }

    // Modbox packs: a .modbox.json list, or a .modbox.zip that carries every mod and setting.
    static QJsonObject buildSnapshotJson(const GameEntry &game, const ProfileEntry &profile);
    static bool exportSnapshotJson(const GameEntry &game,
                                   const ProfileEntry &profile,
                                   const QString &destPath,
                                   QString *error = nullptr);
    static bool exportUniversalBundleZip(const GameEntry &game,
                                         const ProfileEntry &profile,
                                         const Deployer &deployer,
                                         const QString &destZipPath,
                                         QString *error = nullptr);

    // The .r2z that r2modman and Gale read: a list of Thunderstore mods, plus settings. leftOut
    // names the mods a list can't carry. A profile code is the same file as text.
    static bool exportR2z(const GameEntry &game,
                          const ProfileEntry &profile,
                          const QString &destPath,
                          QStringList *leftOut = nullptr,
                          QString *error = nullptr);
    static QByteArray encodeR2ModmanPayload(const GameEntry &game,
                                            const ProfileEntry &profile,
                                            QStringList *leftOut = nullptr,
                                            QString *error = nullptr);

    // Reads .modbox.json, .modbox.zip, .r2z and the text of a profile code, whatever the file is
    // called. Files are unpacked into a folder in workRoot that lasts as long as the contents do.
    static bool readPack(const GameEntry &game,
                         const QString &path,
                         const QString &workRoot,
                         PackContents *out,
                         QString *error = nullptr,
                         const QString &thunderstoreUrl = defaultThunderstoreUrl());

    // Why this pack must not go into this game, or "" when it fits.
    static QString refusal(const GameEntry &game,
                           const PackContents &pack,
                           const QString &dataRoot,
                           const QList<ThunderstoreCommunity> &communities = {});

    // Installing a pack: installPack() makes a new profile and puts in what the pack carries,
    // installDownloaded() adds each download, and finishPack() restores the load order and the
    // settings, returning how many settings files it put in.
    static bool installPack(const GameEntry &game,
                            const QString &wantedProfileName,
                            const PackContents &pack,
                            const Deployer &deployer,
                            PackInstall *out,
                            QString *error = nullptr);
    static bool installDownloaded(const GameEntry &game,
                                  const QString &profileName,
                                  const PackMod &mod,
                                  const QString &archivePath,
                                  const Deployer &deployer,
                                  QString *error = nullptr);
    static int finishPack(const GameEntry &game,
                          const QString &profileName,
                          const PackContents &pack,
                          const Deployer &deployer);

    // Splits "Owner-Name-1.2.3" when it names one exact Thunderstore version.
    static bool parseThunderstoreRef(const QString &ref, QString *owner, QString *name, QString *version);

    // Shares one pack over HTTP so friends, a Steam Deck or a TV box on the same network can pull it.
    bool startLanShare(const QString &filePath, QString *urlOut, QString *error = nullptr);
    void stopLanShare();
    bool isLanSharing() const { return m_server.isListening(); }
    QString lanShareUrl() const { return m_shareUrl; }
    quint16 lanSharePort() const { return m_server.serverPort(); }

    static QString detectLanIpAddress();

signals:
    void lanShareChanged();
    void lanPeerDownloaded(const QString &peerAddress);

private:
    void serve(QTcpSocket *socket);

    QTcpServer m_server;
    QString m_sharedFilePath;
    QByteArray m_sharePath; // The only path the server answers
    QString m_shareUrl;
};
