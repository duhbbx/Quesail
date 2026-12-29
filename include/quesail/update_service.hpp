// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "auto_updater.hpp"
#include "component_manifest.hpp"
#include "driver_packages.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QUrl>
#include <QVector>
#include <optional>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace quesail {

enum class UpdateItemCategory {
    App,
    Component,
    Jdbc
};

enum class UpdateItemState {
    UpToDate,
    Available,
    Downloading,
    Verifying,
    ReadyToApply,
    Applying,
    Applied,
    AppliedPendingRestart,
    Failed
};

struct UpdateItem {
    QString id;
    UpdateItemCategory category = UpdateItemCategory::Component;
    QString name;
    QString description;
    QString currentVersion;
    QString latestVersion;
    QString downloadUrl;
    QString sha256Hex;
    QString signatureHex;
    QString format;
    qint64 byteSize = 0;
    qint64 downloadedBytes = 0;
    qint64 totalBytes = 0;
    UpdateItemState state = UpdateItemState::UpToDate;
    QString stagedPath;
    QString errorMessage;
    int activeUsageCount = 0;
    std::optional<DriverPackage> package;
};

/**
 * @brief Coordinates silent background update checks, HTTP Range resumable downloads,
 *        off-GUI SHA-256 / Ed25519 verification, changelog pagination, and one-click
 *        application of App, Component (Worker/Native/JRE), and installed JDBC updates.
 */
class UpdateService final : public QObject {
    Q_OBJECT

public:
    explicit UpdateService(const QString &currentVersion, QObject *parent = nullptr);
    ~UpdateService() override;

    QString currentVersion() const { return currentVersion_; }
    QString platform() const { return platform_; }
    QString arch() const { return arch_; }
    AppInstallMode installMode() const { return installMode_; }
    QString linuxGlibcVersion() const { return linuxGlibcVersion_; }

    UpdateChannel channel() const { return channel_; }
    void setChannel(UpdateChannel channel);

    bool autoSilentDownload() const { return autoSilentDownload_; }
    void setAutoSilentDownload(bool enabled);

    QString cacheDirectory() const;
    void setCacheDirectoryForTest(const QString &dir);

    bool isChecking() const { return checking_; }
    bool isLoadingMoreChangelog() const { return loadingMoreChangelog_; }
    bool hasMoreChangelog() const { return hasMoreChangelog_; }
    QString changelogError() const { return changelogError_; }
    QString lastError() const { return lastError_; }
    qint64 lastCheckedEpochMs() const { return lastCheckedEpochMs_; }

    const UpdateItem &appItem() const { return appItem_; }
    const QVector<UpdateItem> &componentItems() const { return componentItems_; }
    const QVector<UpdateItem> &jdbcItems() const { return jdbcItems_; }
    const QVector<ChangelogReleaseEntry> &changelogEntries() const { return changelogEntries_; }

    int availableCount(UpdateItemCategory category) const;
    int totalAvailableCount() const;
    int readyCount() const;

    std::optional<UpdateItem> findItem(const QString &id) const;

    void schedulePeriodicChecks(int initialDelayMs = 15000);
    void checkAll(bool manual = false);
    void loadMoreChangelog();

    void downloadItem(const QString &id);
    void cancelDownload(const QString &id);
    void applyComponentOrJdbcUpdate(const QString &id);
    bool launchAppSelfUpdate(const QString &stagedPath, QString *errorOut = nullptr) const;
    void openReleasePage(const QUrl &url = {}) const;

    // Deterministic offline test injection hooks.
    void setAppManifestForTest(const QByteArray &jsonBytes);
    void setComponentsManifestForTest(const ComponentManifest &manifest);
    void setChangelogEntriesForTest(const QVector<ChangelogReleaseEntry> &entries, bool hasMore = false);
    void restoreStagedArtifactsFromCache();
    void pruneOldStagedFiles(const QString &keepFileName);

signals:
    void stateChanged();
    void checkStarted();
    void checkFinished(bool ok, const QString &error);
    void itemChanged(const QString &id);
    void changelogChanged();
    void appUpdateReadyToRestart(const QString &version, const QString &stagedPath);

private:
    struct ActiveDownload {
        QString id;
        QPointer<QNetworkReply> reply;
        QFile *file = nullptr;
        QString partPath;
        QString finalPath;
        qint64 baseOffset = 0;
        qint64 receivedBytes = 0;
        qint64 totalBytes = 0;
        bool aborted = false;
    };

    UpdateItem *mutableItem(const QString &id);
    void loadSettings();
    void saveSettings() const;
    void ensureCacheDir() const;
    void fetchAppManifest();
    void fetchComponentsManifest();
    void fetchChangelogPage(int page, bool append);
    void applyAppManifestBytes(const QByteArray &bytes);
    void rebuildComponentItems();
    void scanInstalledJdbcItems();
    void maybeStartSilentDownloads();
    void finishVerification(const QString &id, const QString &stagedPath, const UpdateVerificationResult &vr);
    void finishComponentApply(const QString &id, bool ok, bool pendingRestart, const QString &error);
    void loadCachedChangelog();
    void saveCachedChangelog(const QByteArray &rawJson, const QString &etag);
    void finishCheckStep();
    void cancelActiveTransfer(const QString &id, bool removePart);

    QString currentVersion_;
    QString platform_;
    QString arch_;
    AppInstallMode installMode_ = AppInstallMode::Portable;
    QString linuxGlibcVersion_;
    UpdateChannel channel_ = UpdateChannel::Stable;
    bool autoSilentDownload_ = true;
    QString cacheDirOverride_;

    bool checking_ = false;
    int pendingCheckSteps_ = 0;
    bool anyCheckError_ = false;
    QString lastError_;
    qint64 lastCheckedEpochMs_ = 0;

    bool loadingMoreChangelog_ = false;
    bool hasMoreChangelog_ = true;
    int changelogPage_ = 1;
    QString changelogEtag_;
    QString changelogError_;

    ReleaseManifest latestAppManifest_;
    ComponentManifest latestComponentManifest_;
    bool hasComponentManifest_ = false;

    UpdateItem appItem_;
    QVector<UpdateItem> componentItems_;
    QVector<UpdateItem> jdbcItems_;
    QVector<ChangelogReleaseEntry> changelogEntries_;

    QHash<QString, ActiveDownload *> activeDownloads_;
    QNetworkAccessManager *network_ = nullptr;
    QThreadPool workerPool_;
    QTimer *periodicTimer_ = nullptr;
    QTimer *initialTimer_ = nullptr;
    Cancellation cancel_;
};

QByteArray normalizeSha256ToHex(const QByteArray &raw);

} // namespace quesail
