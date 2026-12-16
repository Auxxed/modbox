#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTcpServer>

#include "deployer.h"
#include "models.h"

struct R2ProfileImport {
    QString profileName;
    QStringList modStrings; // e.g. "denikson-BepInExPack-5.4.2100"
    QHash<QString, bool> enabledByMod;
    QString extractedDir;
};

class PackSync : public QObject {
    Q_OBJECT

public:
    explicit PackSync(QObject *parent = nullptr);
    ~PackSync() override;

    // 1. Universal Modbox Snapshot (.modbox.json lockfile + .modbox.zip self-contained bundle).
    static QJsonObject buildSnapshotJson(const GameEntry &game,
                                         const ProfileEntry &profile,
                                         const QString &stateRoot);
    static bool exportSnapshotJson(const GameEntry &game,
                                   const ProfileEntry &profile,
                                   const QString &stateRoot,
                                   const QString &destPath,
                                   QString *error = nullptr);
    static bool exportUniversalBundleZip(const GameEntry &game,
                                         const ProfileEntry &profile,
                                         const Deployer &deployer,
                                         const QString &destZipPath,
                                         QString *error = nullptr);
    static bool importUniversalBundle(const GameEntry &game,
                                      const QString &targetProfileName,
                                      const QString &bundlePath,
                                      const Deployer &deployer,
                                      QString *summaryOut = nullptr,
                                      QString *error = nullptr);

    // 2. r2modman / Gale profile code & .r2z payload encoding/decoding.
    static QByteArray encodeR2ModmanPayload(const ProfileEntry &profile, QString *error = nullptr);
    static bool decodeR2ModmanPayload(const QByteArray &rawPayload,
                                      const QString &extractDir,
                                      R2ProfileImport *out,
                                      QString *error = nullptr);
    static bool parseExportR2xYaml(const QString &yamlText, R2ProfileImport *out);
    static int restoreConfigsFromDir(const QString &configsRoot,
                                     const QString &gameInstallPath,
                                     const QString &baseSubdir = {});

    // 3. Ephemeral LAN HTTP server so friends/Steam Deck/HTPC can pull the bundle over local Wi-Fi.
    bool startLanShare(const QString &filePath, QString *urlOut, QString *error = nullptr);
    void stopLanShare();
    bool isLanSharing() const { return m_server.isListening(); }
    QString lanShareUrl() const { return m_shareUrl; }

    static QString detectLanIpAddress();

signals:
    void lanShareChanged();
    void lanPeerDownloaded(const QString &peerAddress);

private:
    QTcpServer m_server;
    QString m_sharedFilePath;
    QString m_shareUrl;
};
