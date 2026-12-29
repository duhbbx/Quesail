// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/update_service.hpp"
#include "quesail/i18n.hpp"
#include "quesail/version.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QRunnable>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>
#include <array>

namespace quesail {
namespace {

constexpr auto kSettingAutoSilent = "updates/autoSilentDownload";
constexpr auto kSettingChannel = "updates/channel";
constexpr auto kSettingChangelogEtag = "updates/changelogEtag";
constexpr auto kSettingLastChecked = "updates/lastCheckedEpochMs";
constexpr auto kAppManifestUrl =
    "https://github.com/duhbbx/Quesail/releases/latest/download/quesail-release-manifest.json";
constexpr auto kGithubReleasesApiBase =
    "https://api.github.com/repos/duhbbx/Quesail/releases";
constexpr int kChangelogPageSize = 10;
constexpr int kPeriodicCheckIntervalMs = 6 * 60 * 60 * 1000;
constexpr qint64 kMaxDownloadBytes = 1024LL * 1024LL * 1024LL; // 1 GiB

constexpr std::array<DriverPackage, 8> kComponentPackages = {
    DriverPackage::MongoWorker,
    DriverPackage::CassandraWorker,
    DriverPackage::KafkaWorker,
    DriverPackage::ZooKeeperWorker,
    DriverPackage::DuckDbWorker,
    DriverPackage::NebulaWorker,
    DriverPackage::ServiceBusWorker,
    DriverPackage::Redis
};

QString componentDisplayName(DriverPackage pkg) {
    switch (pkg) {
    case DriverPackage::MongoWorker: return QStringLiteral("MongoDB Worker");
    case DriverPackage::CassandraWorker: return QStringLiteral("Cassandra Worker");
    case DriverPackage::KafkaWorker: return QStringLiteral("Kafka Worker");
    case DriverPackage::ZooKeeperWorker: return QStringLiteral("ZooKeeper Worker");
    case DriverPackage::DuckDbWorker: return QStringLiteral("DuckDB Worker");
    case DriverPackage::NebulaWorker: return QStringLiteral("NebulaGraph Worker");
    case DriverPackage::ServiceBusWorker: return QStringLiteral("Service Bus Worker");
    case DriverPackage::Redis: return QStringLiteral("Redis Native Library");
    case DriverPackage::Java: return QStringLiteral("Java Runtime (JRE)");
    default: return driverPackageKey(pkg);
    }
}

QString defaultUpdatesCacheDir() {
#if defined(Q_OS_MACOS)
    return QDir::homePath() + QStringLiteral("/Library/Caches/quesail-updates");
#else
    const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!base.isEmpty())
        return QDir(base).filePath(QStringLiteral("updates"));
    return QDir::temp().filePath(QStringLiteral("quesail-updates"));
#endif
}

QByteArray fileSha256Hex(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(64 * 1024);
        if (chunk.isEmpty() && f.error() != QFile::NoError)
            return {};
        hash.addData(chunk);
    }
    return hash.result().toHex().toLower();
}

QString extractJarVersionFromFileName(const QString &fileName) {
    static const QRegularExpression re(QStringLiteral(R"(-(\d+(?:\.\d+)+[^.]*)\.jar$)"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(fileName);
    return match.hasMatch() ? match.captured(1) : QString{};
}

bool isItemActionable(UpdateItemState s) {
    return s == UpdateItemState::Available ||
           s == UpdateItemState::Downloading ||
           s == UpdateItemState::Verifying ||
           s == UpdateItemState::ReadyToApply ||
           s == UpdateItemState::Applying ||
           s == UpdateItemState::Failed;
}

bool extractArchiveToDir(const QString &archivePath, const QString &destDir, QString *errorOut) {
    QDir().mkpath(destDir);
    QProcess proc;
#if defined(Q_OS_WIN)
    if (archivePath.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)) {
        proc.start(QStringLiteral("powershell.exe"),
                   QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"),
                               QStringLiteral("Bypass"), QStringLiteral("-Command"),
                               QStringLiteral("Expand-Archive -LiteralPath '%1' -DestinationPath '%2' -Force")
                                   .arg(QString(archivePath).replace(QLatin1Char('\''), QStringLiteral("''")),
                                        QString(destDir).replace(QLatin1Char('\''), QStringLiteral("''")))});
    } else {
        proc.start(QStringLiteral("tar"), QStringList{QStringLiteral("-xf"), archivePath, QStringLiteral("-C"), destDir});
    }
#else
    if (archivePath.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)) {
        proc.start(QStringLiteral("unzip"), QStringList{QStringLiteral("-o"), archivePath, QStringLiteral("-d"), destDir});
    } else {
        proc.start(QStringLiteral("tar"), QStringList{QStringLiteral("-xf"), archivePath, QStringLiteral("-C"), destDir});
    }
#endif
    if (!proc.waitForFinished(120000) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (errorOut) {
            const QString err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
            *errorOut = err.isEmpty()
                ? quesail::trText(QStringLiteral("解压组件包失败：%1")).arg(QFileInfo(archivePath).fileName())
                : err;
        }
        return false;
    }
    return true;
}

bool copyTree(const QString &src, const QString &dst, QString *errorOut) {
    QDir srcDir(src);
    if (!srcDir.exists())
        return false;
    if (!QDir().mkpath(dst)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建目录：%1")).arg(dst);
        return false;
    }
    const QFileInfoList items = srcDir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    for (const QFileInfo &entry : items) {
        const QString target = QDir(dst).filePath(entry.fileName());
        if (entry.isDir()) {
            if (!copyTree(entry.absoluteFilePath(), target, errorOut))
                return false;
        } else {
            if (QFileInfo::exists(target))
                QFile::remove(target);
            if (!QFile::copy(entry.absoluteFilePath(), target)) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("写入文件失败：%1")).arg(target);
                return false;
            }
            QFile::setPermissions(target, QFile::permissions(entry.absoluteFilePath()));
        }
    }
    return true;
}

class LambdaRunnable final : public QRunnable {
public:
    explicit LambdaRunnable(std::function<void()> fn) : fn_(std::move(fn)) {
        setAutoDelete(true);
    }
    void run() override {
        if (fn_)
            fn_();
    }
private:
    std::function<void()> fn_;
};

} // namespace

UpdateService::UpdateService(const QString &currentVersion, QObject *parent)
    : QObject(parent),
      currentVersion_(currentVersion.isEmpty() ? versionString() : currentVersion),
      platform_(currentUpdatePlatform()),
      arch_(currentUpdateArch()),
      installMode_(detectCurrentInstallMode()),
      linuxGlibcVersion_(detectLinuxGlibcVersion()),
      network_(new QNetworkAccessManager(this)),
      periodicTimer_(new QTimer(this)),
      initialTimer_(new QTimer(this)),
      cancel_(cancellation()) {
    workerPool_.setMaxThreadCount(2);
    loadSettings();

    appItem_.id = QStringLiteral("app:quesail");
    appItem_.category = UpdateItemCategory::App;
    appItem_.name = QStringLiteral("Quesail");
    appItem_.currentVersion = currentVersion_;
    appItem_.state = UpdateItemState::UpToDate;

    periodicTimer_->setInterval(kPeriodicCheckIntervalMs);
    connect(periodicTimer_, &QTimer::timeout, this, [this] { checkAll(false); });

    initialTimer_->setSingleShot(true);
    connect(initialTimer_, &QTimer::timeout, this, [this] {
        checkAll(false);
        periodicTimer_->start();
    });

    loadCachedChangelog();
}

UpdateService::~UpdateService() {
    if (cancel_)
        cancel_->store(true);
    if (initialTimer_)
        initialTimer_->stop();
    if (periodicTimer_)
        periodicTimer_->stop();
    const QStringList activeIds = activeDownloads_.keys();
    for (const QString &id : activeIds)
        cancelActiveTransfer(id, false);
    workerPool_.waitForDone(3000);
}

void UpdateService::setChannel(UpdateChannel channel) {
    if (channel_ == channel)
        return;
    channel_ = channel;
    saveSettings();
    emit stateChanged();
}

void UpdateService::setAutoSilentDownload(bool enabled) {
    if (autoSilentDownload_ == enabled)
        return;
    autoSilentDownload_ = enabled;
    saveSettings();
    if (enabled)
        maybeStartSilentDownloads();
    emit stateChanged();
}

QString UpdateService::cacheDirectory() const {
    return cacheDirOverride_.isEmpty() ? defaultUpdatesCacheDir() : cacheDirOverride_;
}

void UpdateService::setCacheDirectoryForTest(const QString &dir) {
    cacheDirOverride_ = dir;
    ensureCacheDir();
}

void UpdateService::loadSettings() {
    QSettings settings;
    autoSilentDownload_ = settings.value(QLatin1String(kSettingAutoSilent), true).toBool();
    channel_ = updateChannelFromKey(settings.value(QLatin1String(kSettingChannel), QStringLiteral("stable")).toString());
    changelogEtag_ = settings.value(QLatin1String(kSettingChangelogEtag)).toString();
    lastCheckedEpochMs_ = settings.value(QLatin1String(kSettingLastChecked), 0).toLongLong();
}

void UpdateService::saveSettings() const {
    QSettings settings;
    settings.setValue(QLatin1String(kSettingAutoSilent), autoSilentDownload_);
    settings.setValue(QLatin1String(kSettingChannel), updateChannelKey(channel_));
    if (!changelogEtag_.isEmpty())
        settings.setValue(QLatin1String(kSettingChangelogEtag), changelogEtag_);
    if (lastCheckedEpochMs_ > 0)
        settings.setValue(QLatin1String(kSettingLastChecked), lastCheckedEpochMs_);
}

void UpdateService::ensureCacheDir() const {
    const QString root = cacheDirectory();
    QDir().mkpath(QDir(root).filePath(QStringLiteral("ready")));
    QDir().mkpath(QDir(root).filePath(QStringLiteral("partial")));
#if defined(Q_OS_MACOS)
    const QString marker = QDir(root).filePath(QStringLiteral(".metadata_never_index"));
    if (!QFileInfo::exists(marker)) {
        QFile f(marker);
        if (f.open(QIODevice::WriteOnly))
            f.close();
    }
#endif
}

int UpdateService::availableCount(UpdateItemCategory category) const {
    if (category == UpdateItemCategory::App)
        return isItemActionable(appItem_.state) ? 1 : 0;
    const auto &list = (category == UpdateItemCategory::Component) ? componentItems_ : jdbcItems_;
    int count = 0;
    for (const auto &it : list) {
        if (isItemActionable(it.state))
            ++count;
    }
    return count;
}

int UpdateService::totalAvailableCount() const {
    return availableCount(UpdateItemCategory::App) +
           availableCount(UpdateItemCategory::Component) +
           availableCount(UpdateItemCategory::Jdbc);
}

int UpdateService::readyCount() const {
    int count = 0;
    if (appItem_.state == UpdateItemState::ReadyToApply)
        ++count;
    for (const auto &it : componentItems_)
        if (it.state == UpdateItemState::ReadyToApply) ++count;
    for (const auto &it : jdbcItems_)
        if (it.state == UpdateItemState::ReadyToApply) ++count;
    return count;
}

std::optional<UpdateItem> UpdateService::findItem(const QString &id) const {
    if (appItem_.id == id)
        return appItem_;
    for (const auto &it : componentItems_)
        if (it.id == id) return it;
    for (const auto &it : jdbcItems_)
        if (it.id == id) return it;
    return std::nullopt;
}

UpdateItem *UpdateService::mutableItem(const QString &id) {
    if (appItem_.id == id)
        return &appItem_;
    for (int i = 0; i < int(componentItems_.size()); ++i)
        if (componentItems_[i].id == id) return &componentItems_[i];
    for (int i = 0; i < int(jdbcItems_.size()); ++i)
        if (jdbcItems_[i].id == id) return &jdbcItems_[i];
    return nullptr;
}

void UpdateService::schedulePeriodicChecks(int initialDelayMs) {
    initialTimer_->start(qMax(1000, initialDelayMs));
}

void UpdateService::checkAll(bool /*manual*/) {
    if (checking_)
        return;
    ensureCacheDir();
    checking_ = true;
    anyCheckError_ = false;
    lastError_.clear();
    pendingCheckSteps_ = 3;
    emit checkStarted();
    emit stateChanged();

    scanInstalledJdbcItems();
    fetchAppManifest();
    fetchComponentsManifest();
    fetchChangelogPage(1, false);
}

void UpdateService::finishCheckStep() {
    if (--pendingCheckSteps_ > 0)
        return;
    checking_ = false;
    lastCheckedEpochMs_ = QDateTime::currentMSecsSinceEpoch();
    saveSettings();
    restoreStagedArtifactsFromCache();
    maybeStartSilentDownloads();
    emit stateChanged();
    emit checkFinished(!anyCheckError_, lastError_);
}

void UpdateService::fetchAppManifest() {
    QUrl url(QString::fromLatin1(kAppManifestUrl));
    const QString overrideUrl = qEnvironmentVariable("QUESAIL_RELEASE_MANIFEST_URL").trimmed();
    if (!overrideUrl.isEmpty())
        url = QUrl(overrideUrl, QUrl::StrictMode);
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Quesail-UpdateCenter");
    req.setTransferTimeout(15000);
    auto *reply = network_->get(req);
    QPointer<UpdateService> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply] {
        if (!self) {
            reply->deleteLater();
            return;
        }
        const QByteArray bytes = reply->readAll();
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();
        if (err == QNetworkReply::NoError && !bytes.isEmpty()) {
            self->applyAppManifestBytes(bytes);
        } else {
            self->anyCheckError_ = true;
            if (self->lastError_.isEmpty())
                self->lastError_ = errStr;
        }
        self->finishCheckStep();
    });
}

void UpdateService::applyAppManifestBytes(const QByteArray &bytes) {
    QString err;
    ReleaseManifest manifest = parseReleaseManifest(bytes, &err);
    if (!err.isEmpty()) {
        anyCheckError_ = true;
        if (lastError_.isEmpty())
            lastError_ = err;
        return;
    }
    latestAppManifest_ = manifest;
    appItem_.currentVersion = currentVersion_;
    appItem_.latestVersion = manifest.version;
    appItem_.description = stripDownloadMatrixFromNotes(manifest.releaseNotes);

    const bool newer = compareSemVer(manifest.version, currentVersion_) > 0;
    const auto matched = selectArtifactForHost(manifest, platform_, arch_, installMode_, linuxGlibcVersion_);
    if (newer && matched.has_value()) {
        appItem_.downloadUrl = matched->downloadUrl;
        appItem_.sha256Hex = matched->sha256Hex;
        appItem_.signatureHex = matched->signatureHex;
        appItem_.format = matched->format;
        appItem_.byteSize = matched->byteSize;
        if (appItem_.state != UpdateItemState::Downloading &&
            appItem_.state != UpdateItemState::Verifying &&
            appItem_.state != UpdateItemState::ReadyToApply &&
            appItem_.state != UpdateItemState::Applying) {
            appItem_.state = UpdateItemState::Available;
        }
    } else if (!newer) {
        appItem_.state = UpdateItemState::UpToDate;
        appItem_.stagedPath.clear();
    }
    emit itemChanged(appItem_.id);
}

void UpdateService::fetchComponentsManifest() {
    QNetworkRequest req(componentsManifestUrl());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Quesail-UpdateCenter");
    req.setTransferTimeout(15000);
    auto *reply = network_->get(req);
    QPointer<UpdateService> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply] {
        if (!self) {
            reply->deleteLater();
            return;
        }
        const QByteArray bytes = reply->readAll();
        const auto err = reply->error();
        reply->deleteLater();
        if (err == QNetworkReply::NoError && !bytes.isEmpty()) {
            QString parseErr;
            const auto parsed = parseComponentManifest(bytes, &parseErr);
            if (parsed.valid) {
                self->latestComponentManifest_ = parsed;
                self->hasComponentManifest_ = true;
                self->rebuildComponentItems();
            }
        }
        self->finishCheckStep();
    });
}

void UpdateService::rebuildComponentItems() {
    QVector<UpdateItem> next;
    if (!hasComponentManifest_) {
        componentItems_ = next;
        return;
    }
    for (DriverPackage pkg : kComponentPackages) {
        const QString pkgDir = driverPackageDirectory(pkg);
        if (!QDir(pkgDir).exists())
            continue;
        UpdateItem item;
        item.id = QStringLiteral("component:%1").arg(driverPackageKey(pkg));
        item.category = UpdateItemCategory::Component;
        item.name = componentDisplayName(pkg);
        item.package = pkg;
        item.activeUsageCount = isWorkerPackage(pkg) ? activeWorkerProcessCount(pkg) : 0;

        if (isWorkerPackage(pkg)) {
            const WorkerManifest installed = readWorkerManifest(pkgDir);
            item.currentVersion = installed.engineVersion.isEmpty() ? installed.workerVersion : installed.engineVersion;
            QString remoteVer;
            ComponentAssetEntry selected;
            if (isWorkerUpdateAvailableFromManifest(pkg, installed, latestComponentManifest_, &remoteVer, &selected)) {
                const QByteArray shaHex = normalizeSha256ToHex(selected.sha256);
                if (shaHex.isEmpty())
                    continue;
                item.latestVersion = remoteVer;
                item.downloadUrl = selected.url.toString();
                item.sha256Hex = QString::fromLatin1(shaHex);
                item.byteSize = selected.sizeBytes;
                item.format = selected.file.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)
                    ? QStringLiteral("zip") : QStringLiteral("tar.gz");
                item.state = UpdateItemState::Available;
            } else {
                continue;
            }
        } else {
            const auto selected = selectComponentAsset(latestComponentManifest_, pkg);
            if (!selected.has_value())
                continue;
            const QByteArray shaHex = normalizeSha256ToHex(selected->sha256);
            if (shaHex.isEmpty())
                continue;
            if (pkg == DriverPackage::Redis) {
                const QString libPath = QDir(pkgDir).filePath(redisPackageLibraryName());
                if (QFileInfo::exists(libPath) && fileSha256Hex(libPath) == shaHex)
                    continue;
            }
            item.latestVersion = selected->engineVersion.isEmpty() ? selected->workerVersion : selected->engineVersion;
            item.downloadUrl = selected->url.toString();
            item.sha256Hex = QString::fromLatin1(shaHex);
            item.byteSize = selected->sizeBytes;
            item.format = selected->file.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive)
                ? QStringLiteral("zip") : QStringLiteral("tar.gz");
            item.state = UpdateItemState::Available;
        }
        // Preserve active state if already downloading/ready
        if (auto old = findItem(item.id); old.has_value() && old->sha256Hex == item.sha256Hex &&
            (old->state == UpdateItemState::Downloading ||
             old->state == UpdateItemState::Verifying ||
             old->state == UpdateItemState::ReadyToApply ||
             old->state == UpdateItemState::Applied ||
             old->state == UpdateItemState::AppliedPendingRestart)) {
            item.state = old->state;
            item.stagedPath = old->stagedPath;
            item.downloadedBytes = old->downloadedBytes;
            item.totalBytes = old->totalBytes;
        }
        next.push_back(std::move(item));
    }
    componentItems_ = std::move(next);
}

void UpdateService::scanInstalledJdbcItems() {
    QVector<UpdateItem> next;
    static const std::array<DatabaseKind, 24> kJdbcDrivers = {
        DatabaseKind::PostgreSQL, DatabaseKind::Dameng, DatabaseKind::Kingbase,
        DatabaseKind::Db2, DatabaseKind::GaussDb, DatabaseKind::OpenGauss,
        DatabaseKind::Trino, DatabaseKind::PrestoSql, DatabaseKind::H2,
        DatabaseKind::Hive, DatabaseKind::Neo4j, DatabaseKind::Spanner,
        DatabaseKind::Snowflake, DatabaseKind::Redshift, DatabaseKind::SapHana,
        DatabaseKind::Teradata, DatabaseKind::Vertica, DatabaseKind::Exasol,
        DatabaseKind::Informix, DatabaseKind::HsqlDb, DatabaseKind::Derby,
        DatabaseKind::DatabricksSql, DatabaseKind::Dremio, DatabaseKind::Kylin
    };
    for (DatabaseKind kind : kJdbcDrivers) {
        const auto pkgOpt = managedPackageForDriver(kind);
        if (!pkgOpt.has_value() || !isJdbcPackage(*pkgOpt))
            continue;
        const QString jarPath = managedJdbcJar(kind);
        if (jarPath.isEmpty() || !QFileInfo::exists(jarPath))
            continue;
        const DriverDownload dl = driverDownload(*pkgOpt);
        if (dl.sha256.isEmpty() || !dl.url.isValid())
            continue;
        const QByteArray localHash = fileSha256Hex(jarPath);
        const QByteArray expectedHash = normalizeSha256ToHex(dl.sha256);
        if (localHash.isEmpty() || expectedHash.isEmpty() || localHash == expectedHash)
            continue;
        UpdateItem item;
        item.id = QStringLiteral("jdbc:%1").arg(driverPackageKey(*pkgOpt));
        item.category = UpdateItemCategory::Jdbc;
        const QString remoteName = QFileInfo(dl.asset).fileName();
        const QString localVer = extractJarVersionFromFileName(QFileInfo(jarPath).fileName());
        const QString remoteVer = extractJarVersionFromFileName(remoteName);
        item.name = remoteName;
        item.description = databaseKindName(kind);
        if (!localVer.isEmpty() && !remoteVer.isEmpty() && localVer != remoteVer) {
            item.currentVersion = localVer;
            item.latestVersion = remoteVer;
        } else {
            item.currentVersion = QString::fromLatin1(localHash.left(8));
            item.latestVersion = QString::fromLatin1(expectedHash.left(8));
        }
        item.downloadUrl = dl.url.toString();
        item.sha256Hex = QString::fromLatin1(expectedHash);
        item.byteSize = 0;
        item.format = QStringLiteral("jar");
        item.package = *pkgOpt;
        item.state = UpdateItemState::Available;
        if (auto old = findItem(item.id); old.has_value() && old->sha256Hex == item.sha256Hex &&
            (old->state == UpdateItemState::Downloading ||
             old->state == UpdateItemState::Verifying ||
             old->state == UpdateItemState::ReadyToApply ||
             old->state == UpdateItemState::Applied ||
             old->state == UpdateItemState::AppliedPendingRestart)) {
            item.state = old->state;
            item.stagedPath = old->stagedPath;
            item.downloadedBytes = old->downloadedBytes;
            item.totalBytes = old->totalBytes;
        }
        next.push_back(std::move(item));
    }
    jdbcItems_ = std::move(next);
}

void UpdateService::fetchChangelogPage(int page, bool append) {
    if (append) {
        if (loadingMoreChangelog_)
            return;
        loadingMoreChangelog_ = true;
        emit changelogChanged();
    } else {
        changelogError_.clear();
    }
    QUrl url(QStringLiteral("%1?per_page=%2&page=%3")
                 .arg(QString::fromLatin1(kGithubReleasesApiBase))
                 .arg(kChangelogPageSize)
                 .arg(page));
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", "Quesail-UpdateCenter");
    if (!append && !changelogEtag_.isEmpty() && !changelogEntries_.isEmpty())
        req.setRawHeader("If-None-Match", changelogEtag_.toUtf8());
    req.setTransferTimeout(15000);
    auto *reply = network_->get(req);
    QPointer<UpdateService> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply, page, append] {
        if (!self) {
            reply->deleteLater();
            return;
        }
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString newEtag = QString::fromLatin1(reply->rawHeader("ETag")).trimmed();
        const QByteArray bytes = reply->readAll();
        const auto err = reply->error();
        const QString errText = reply->errorString();
        reply->deleteLater();

        if (append)
            self->loadingMoreChangelog_ = false;

        if (httpStatus == 304 && !append) {
            if (!self->changelogEntries_.isEmpty()) {
                self->changelogError_.clear();
                self->finishCheckStep();
                return;
            }
            // Cache missing despite stored ETag: clear stale ETag and retry once without If-None-Match.
            if (!self->changelogEtag_.isEmpty()) {
                self->changelogEtag_.clear();
                self->saveSettings();
                self->fetchChangelogPage(page, false);
                return;
            }
            self->changelogError_ = quesail::trText(QStringLiteral("未获取到更新日志缓存，请稍后重试。"));
            emit self->changelogChanged();
        } else if (err == QNetworkReply::NoError && httpStatus >= 200 && httpStatus < 300 && !bytes.isEmpty()) {
            QString parseErr;
            const auto parsed = parseGithubReleasesChangelog(bytes, &parseErr);
            if (parseErr.isEmpty()) {
                self->changelogError_.clear();
                self->changelogPage_ = page;
                self->hasMoreChangelog_ = (parsed.size() >= kChangelogPageSize);
                if (append) {
                    for (const auto &e : parsed) {
                        const bool exists = std::any_of(self->changelogEntries_.cbegin(), self->changelogEntries_.cend(),
                                                        [&](const ChangelogReleaseEntry &cur) { return cur.tag == e.tag; });
                        if (!exists)
                            self->changelogEntries_.push_back(e);
                    }
                } else {
                    self->changelogEntries_ = parsed;
                    self->saveCachedChangelog(bytes, newEtag);
                }
                if (!self->changelogEntries_.isEmpty()) {
                    for (int i = 0; i < int(self->changelogEntries_.size()); ++i)
                        self->changelogEntries_[i].isNewest = (i == 0);
                }
                emit self->changelogChanged();
            } else {
                self->changelogError_ = quesail::trText(QStringLiteral("获取更新日志失败：%1")).arg(parseErr);
                emit self->changelogChanged();
            }
        } else if (httpStatus == 403 || httpStatus == 429) {
            self->changelogError_ = quesail::trText(QStringLiteral("GitHub API 请求频率受限，请稍后重试或前往发布页查看。"));
            emit self->changelogChanged();
        } else {
            const QString reason = !errText.trimmed().isEmpty()
                                       ? errText.trimmed()
                                       : quesail::trText(QStringLiteral("HTTP %1")).arg(httpStatus);
            self->changelogError_ = quesail::trText(QStringLiteral("获取更新日志失败：%1")).arg(reason);
            emit self->changelogChanged();
        }
        if (!append)
            self->finishCheckStep();
    });
}

void UpdateService::loadMoreChangelog() {
    if (!hasMoreChangelog_ || loadingMoreChangelog_)
        return;
    fetchChangelogPage(changelogPage_ + 1, true);
}

void UpdateService::loadCachedChangelog() {
    const QString path = QDir(cacheDirectory()).filePath(QStringLiteral("changelog.json"));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QByteArray bytes = f.read(2 * 1024 * 1024);
    if (bytes.isEmpty())
        return;
    QString err;
    const auto parsed = parseGithubReleasesChangelog(bytes, &err);
    if (err.isEmpty() && !parsed.isEmpty()) {
        changelogEntries_ = parsed;
        emit changelogChanged();
    }
}

void UpdateService::saveCachedChangelog(const QByteArray &rawJson, const QString &etag) {
    ensureCacheDir();
    const QString path = QDir(cacheDirectory()).filePath(QStringLiteral("changelog.json"));
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(rawJson);
        f.commit();
    }
    if (!etag.isEmpty()) {
        changelogEtag_ = etag;
        saveSettings();
    }
}

void UpdateService::restoreStagedArtifactsFromCache() {
    ensureCacheDir();
    const QString readyDir = QDir(cacheDirectory()).filePath(QStringLiteral("ready"));
    auto tryRestore = [&](UpdateItem &item) {
        if (item.state != UpdateItemState::Available || item.downloadUrl.isEmpty() || item.sha256Hex.isEmpty())
            return;
        const QString fileName = QUrl(item.downloadUrl).fileName();
        if (fileName.isEmpty())
            return;
        const QString candidate = QDir(readyDir).filePath(fileName);
        if (!QFileInfo::exists(candidate))
            return;
        item.state = UpdateItemState::Verifying;
        const QString itemId = item.id;
        const QString expectedSha = item.sha256Hex;
        const QString expectedSig = item.signatureHex;
        const Cancellation cancel = cancel_;
        QPointer<UpdateService> self(this);
        workerPool_.start(new LambdaRunnable([self, itemId, candidate, expectedSha, expectedSig, cancel] {
            const UpdateVerificationResult vr =
                verifyFileSha256Cancellable(candidate, expectedSha, expectedSig, cancel);
            if (!self)
                return;
            QMetaObject::invokeMethod(self, [self, itemId, candidate, vr] {
                if (self)
                    self->finishVerification(itemId, candidate, vr);
            }, Qt::QueuedConnection);
        }));
    };
    tryRestore(appItem_);
    for (int i = 0; i < int(componentItems_.size()); ++i)
        tryRestore(componentItems_[i]);
    for (int i = 0; i < int(jdbcItems_.size()); ++i)
        tryRestore(jdbcItems_[i]);
}

void UpdateService::pruneOldStagedFiles(const QString &keepFileName) {
    const QString readyDir = QDir(cacheDirectory()).filePath(QStringLiteral("ready"));
    QDir dir(readyDir);
    if (!dir.exists())
        return;
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files)) {
        if (fi.fileName() == keepFileName)
            continue;
        if (keepFileName.contains(QLatin1String("Quesail-")) && fi.fileName().contains(QLatin1String("Quesail-"))) {
            const bool keepIsApp = !keepFileName.contains(QLatin1String("Driver-")) &&
                                   !keepFileName.contains(QLatin1String("Worker-"));
            const bool curIsApp = !fi.fileName().contains(QLatin1String("Driver-")) &&
                                  !fi.fileName().contains(QLatin1String("Worker-"));
            if (keepIsApp && curIsApp)
                QFile::remove(fi.absoluteFilePath());
        }
    }
}

void UpdateService::maybeStartSilentDownloads() {
    if (!autoSilentDownload_)
        return;
    if (appItem_.state == UpdateItemState::Available && !appItem_.downloadUrl.isEmpty())
        downloadItem(appItem_.id);
    for (int i = 0; i < int(componentItems_.size()); ++i) {
        if (componentItems_[i].state == UpdateItemState::Available)
            downloadItem(componentItems_[i].id);
    }
    for (int i = 0; i < int(jdbcItems_.size()); ++i) {
        if (jdbcItems_[i].state == UpdateItemState::Available)
            downloadItem(jdbcItems_[i].id);
    }
}

void UpdateService::downloadItem(const QString &id) {
    UpdateItem *item = mutableItem(id);
    if (!item || item->downloadUrl.isEmpty())
        return;
    if (activeDownloads_.contains(id) || item->state == UpdateItemState::ReadyToApply ||
        item->state == UpdateItemState::Verifying || item->state == UpdateItemState::Applying) {
        return;
    }

    ensureCacheDir();
    const QString fileName = QUrl(item->downloadUrl).fileName();
    if (fileName.isEmpty())
        return;

    auto *dl = new ActiveDownload;
    dl->id = id;
    dl->partPath = QDir(cacheDirectory()).filePath(QStringLiteral("partial/") + fileName + QStringLiteral(".part"));
    dl->finalPath = QDir(cacheDirectory()).filePath(QStringLiteral("ready/") + fileName);
    const qint64 existingSize = QFileInfo::exists(dl->partPath) ? QFileInfo(dl->partPath).size() : 0;
    dl->baseOffset = existingSize;
    dl->file = new QFile(dl->partPath, this);
    const QIODevice::OpenMode mode = existingSize > 0
        ? (QIODevice::WriteOnly | QIODevice::Append)
        : (QIODevice::WriteOnly | QIODevice::Truncate);
    if (!dl->file->open(mode)) {
        item->state = UpdateItemState::Failed;
        item->errorMessage = quesail::trText(QStringLiteral("无法写入下载缓存：%1")).arg(dl->partPath);
        delete dl->file;
        delete dl;
        emit itemChanged(id);
        emit stateChanged();
        return;
    }

    QNetworkRequest req(QUrl(item->downloadUrl, QUrl::StrictMode));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Quesail-UpdateCenter");
    req.setTransferTimeout(60000);
    if (existingSize > 0)
        req.setRawHeader("Range", QStringLiteral("bytes=%1-").arg(existingSize).toLatin1());

    dl->reply = network_->get(req);
    activeDownloads_.insert(id, dl);

    item->state = UpdateItemState::Downloading;
    item->errorMessage.clear();
    item->downloadedBytes = existingSize;
    item->totalBytes = item->byteSize;
    emit itemChanged(id);
    emit stateChanged();

    QPointer<UpdateService> self(this);
    connect(dl->reply, &QNetworkReply::readyRead, this, [self, id] {
        if (!self || !self->activeDownloads_.contains(id))
            return;
        ActiveDownload *d = self->activeDownloads_.value(id);
        if (!d || d->aborted || !d->reply || !d->file)
            return;
        const int httpStatus = d->reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // If server ignored Range and returned 200 OK, reset partial file.
        if (d->baseOffset > 0 && d->receivedBytes == 0 && httpStatus == 200) {
            d->file->resize(0);
            d->file->seek(0);
            d->baseOffset = 0;
        }
        const QByteArray chunk = d->reply->readAll();
        if (d->baseOffset + d->receivedBytes + chunk.size() > kMaxDownloadBytes) {
            d->aborted = true;
            d->reply->abort();
            return;
        }
        d->file->write(chunk);
        d->receivedBytes += chunk.size();
        if (UpdateItem *cur = self->mutableItem(id)) {
            cur->downloadedBytes = d->baseOffset + d->receivedBytes;
            if (d->totalBytes > 0)
                cur->totalBytes = d->totalBytes;
            emit self->itemChanged(id);
        }
    });

    connect(dl->reply, &QNetworkReply::downloadProgress, this, [self, id](qint64 got, qint64 total) {
        if (!self || !self->activeDownloads_.contains(id))
            return;
        ActiveDownload *d = self->activeDownloads_.value(id);
        if (!d)
            return;
        if (total > 0)
            d->totalBytes = d->baseOffset + total;
        if (UpdateItem *cur = self->mutableItem(id)) {
            cur->downloadedBytes = d->baseOffset + got;
            if (d->totalBytes > 0)
                cur->totalBytes = d->totalBytes;
            emit self->itemChanged(id);
        }
    });

    connect(dl->reply, &QNetworkReply::finished, this, [self, id] {
        if (!self || !self->activeDownloads_.contains(id))
            return;
        ActiveDownload *d = self->activeDownloads_.take(id);
        if (!d)
            return;
        const bool aborted = d->aborted;
        const auto err = d->reply ? d->reply->error() : QNetworkReply::OperationCanceledError;
        const QString errStr = d->reply ? d->reply->errorString() : QString();
        const QString partPath = d->partPath;
        const QString finalPath = d->finalPath;
        if (d->file) {
            d->file->flush();
            d->file->close();
            delete d->file;
            d->file = nullptr;
        }
        if (d->reply)
            d->reply->deleteLater();
        delete d;

        UpdateItem *cur = self->mutableItem(id);
        if (!cur)
            return;
        if (aborted || err != QNetworkReply::NoError) {
            if (err != QNetworkReply::OperationCanceledError) {
                cur->state = UpdateItemState::Failed;
                cur->errorMessage = errStr;
            } else {
                cur->state = UpdateItemState::Available;
            }
            emit self->itemChanged(id);
            emit self->stateChanged();
            return;
        }

        if (QFileInfo::exists(finalPath))
            QFile::remove(finalPath);
        if (!QFile::rename(partPath, finalPath)) {
            cur->state = UpdateItemState::Failed;
            cur->errorMessage = quesail::trText(QStringLiteral("移动更新包失败：%1")).arg(finalPath);
            emit self->itemChanged(id);
            emit self->stateChanged();
            return;
        }

        cur->state = UpdateItemState::Verifying;
        const QString expectedSha = cur->sha256Hex;
        const QString expectedSig = cur->signatureHex;
        const Cancellation cancel = self->cancel_;
        emit self->itemChanged(id);
        self->workerPool_.start(new LambdaRunnable([self, id, finalPath, expectedSha, expectedSig, cancel] {
            const UpdateVerificationResult vr =
                verifyFileSha256Cancellable(finalPath, expectedSha, expectedSig, cancel);
            if (!self)
                return;
            QMetaObject::invokeMethod(self, [self, id, finalPath, vr] {
                if (self)
                    self->finishVerification(id, finalPath, vr);
            }, Qt::QueuedConnection);
        }));
    });
}

void UpdateService::finishVerification(const QString &id,
                                       const QString &stagedPath,
                                       const UpdateVerificationResult &vr) {
    UpdateItem *cur = mutableItem(id);
    if (!cur)
        return;
    const bool valid = vr.sha256Valid && (cur->signatureHex.isEmpty() || vr.signatureFormatValid);
    if (valid) {
        cur->state = UpdateItemState::ReadyToApply;
        cur->stagedPath = stagedPath;
        cur->downloadedBytes = vr.actualBytes;
        cur->totalBytes = vr.actualBytes;
        cur->errorMessage.clear();
        pruneOldStagedFiles(QFileInfo(stagedPath).fileName());
        if (cur->category == UpdateItemCategory::App)
            emit appUpdateReadyToRestart(cur->latestVersion, stagedPath);
    } else {
        QFile::remove(stagedPath);
        cur->stagedPath.clear();
        cur->state = UpdateItemState::Failed;
        cur->errorMessage = vr.error.isEmpty()
            ? quesail::trText(QStringLiteral("更新包校验失败，已清理缓存。"))
            : vr.error;
    }
    emit itemChanged(id);
    emit stateChanged();
}

void UpdateService::cancelDownload(const QString &id) {
    cancelActiveTransfer(id, false);
    if (UpdateItem *cur = mutableItem(id); cur && cur->state == UpdateItemState::Downloading) {
        cur->state = UpdateItemState::Available;
        emit itemChanged(id);
        emit stateChanged();
    }
}

void UpdateService::cancelActiveTransfer(const QString &id, bool removePart) {
    ActiveDownload *d = activeDownloads_.take(id);
    if (!d)
        return;
    d->aborted = true;
    if (d->reply) {
        d->reply->abort();
        d->reply->deleteLater();
    }
    if (d->file) {
        d->file->close();
        delete d->file;
        d->file = nullptr;
    }
    if (removePart && !d->partPath.isEmpty())
        QFile::remove(d->partPath);
    delete d;
}

void UpdateService::applyComponentOrJdbcUpdate(const QString &id) {
    UpdateItem *cur = mutableItem(id);
    if (!cur || !cur->package.has_value())
        return;
    if (cur->state != UpdateItemState::ReadyToApply || cur->stagedPath.isEmpty()) {
        downloadItem(id);
        return;
    }
    cur->state = UpdateItemState::Applying;
    const DriverPackage pkg = *cur->package;
    const QString staged = cur->stagedPath;
    const QString expectedSha = cur->sha256Hex;
    const bool isJdbc = (cur->category == UpdateItemCategory::Jdbc);
    const int activeCount = isWorkerPackage(pkg) ? activeWorkerProcessCount(pkg) : 0;
    emit itemChanged(id);
    emit stateChanged();

    QPointer<UpdateService> self(this);
    workerPool_.start(new LambdaRunnable([self, id, pkg, staged, expectedSha, isJdbc, activeCount] {
        QString err;
        bool ok = false;
        bool pendingRestart = false;
        const QByteArray actualHash = fileSha256Hex(staged);
        if (!expectedSha.isEmpty() && QString::fromLatin1(actualHash).compare(expectedSha, Qt::CaseInsensitive) != 0) {
            err = quesail::trText(QStringLiteral("安装包 SHA-256 校验不匹配。"));
        } else {
            const QString targetDir = driverPackageDirectory(pkg);
            QDir().mkpath(targetDir);
            if (isJdbc) {
                const QString dstJar = QDir(targetDir).filePath(QFileInfo(staged).fileName());
                if (QFileInfo::exists(dstJar))
                    QFile::remove(dstJar);
                ok = QFile::copy(staged, dstJar);
                if (!ok)
                    err = quesail::trText(QStringLiteral("替换 JDBC 驱动失败：%1")).arg(dstJar);
                else
                    pendingRestart = true;
            } else if (activeCount > 0) {
                const QString nextDir = targetDir + QStringLiteral(".pending-update");
                QDir(nextDir).removeRecursively();
                ok = extractArchiveToDir(staged, nextDir, &err);
                pendingRestart = ok;
            } else {
                const QString tempDir = targetDir + QStringLiteral(".staging-update");
                QDir(tempDir).removeRecursively();
                if (extractArchiveToDir(staged, tempDir, &err)) {
                    ok = copyTree(tempDir, targetDir, &err);
                    QDir(tempDir).removeRecursively();
                }
            }
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, id, ok, pendingRestart, err] {
            if (self)
                self->finishComponentApply(id, ok, pendingRestart, err);
        }, Qt::QueuedConnection);
    }));
}

void UpdateService::finishComponentApply(const QString &id,
                                         bool ok,
                                         bool pendingRestart,
                                         const QString &error) {
    UpdateItem *cur = mutableItem(id);
    if (!cur)
        return;
    if (ok) {
        cur->state = pendingRestart ? UpdateItemState::AppliedPendingRestart : UpdateItemState::Applied;
        cur->errorMessage.clear();
    } else {
        cur->state = UpdateItemState::Failed;
        cur->errorMessage = error;
    }
    emit itemChanged(id);
    emit stateChanged();
}

bool UpdateService::launchAppSelfUpdate(const QString &stagedPath, QString *errorOut) const {
    const QString workDir = QDir(cacheDirectory()).filePath(QStringLiteral("apply"));
    QDir().mkpath(workDir);
    const SelfUpdateCommandSpec spec = buildSelfUpdateCommandSpec(
        stagedPath,
        QCoreApplication::applicationFilePath(),
        installMode_,
        QCoreApplication::applicationPid(),
        workDir);
    if (!spec.error.isEmpty()) {
        if (errorOut)
            *errorOut = spec.error;
        return false;
    }
    if (!spec.helperScriptPath.isEmpty()) {
        QFile f(spec.helperScriptPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("无法写入更新脚本：%1")).arg(spec.helperScriptPath);
            return false;
        }
        f.write(spec.helperScriptContent.toUtf8());
        f.close();
        QFile::setPermissions(spec.helperScriptPath,
                              QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                              QFile::ReadGroup | QFile::ExeGroup);
    }
    if (!QProcess::startDetached(spec.program, spec.arguments)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("启动更新程序失败：%1")).arg(spec.program);
        return false;
    }
    return true;
}

void UpdateService::openReleasePage(const QUrl &url) const {
    Q_UNUSED(url);
}

void UpdateService::setAppManifestForTest(const QByteArray &jsonBytes) {
    applyAppManifestBytes(jsonBytes);
    emit stateChanged();
}

void UpdateService::setComponentsManifestForTest(const ComponentManifest &manifest) {
    latestComponentManifest_ = manifest;
    hasComponentManifest_ = manifest.valid;
    rebuildComponentItems();
    emit stateChanged();
}

void UpdateService::setChangelogEntriesForTest(const QVector<ChangelogReleaseEntry> &entries, bool hasMore) {
    changelogEntries_ = entries;
    if (!changelogEntries_.isEmpty()) {
        for (int i = 0; i < int(changelogEntries_.size()); ++i)
            changelogEntries_[i].isNewest = (i == 0);
    }
    hasMoreChangelog_ = hasMore;
    emit changelogChanged();
}

QByteArray normalizeSha256ToHex(const QByteArray &raw) {
    if (raw.size() == 32)
        return raw.toHex().toLower();
    if (raw.size() == 64) {
        for (const char ch : raw) {
            const bool isHex = (ch >= '0' && ch <= '9') ||
                               (ch >= 'a' && ch <= 'f') ||
                               (ch >= 'A' && ch <= 'F');
            if (!isHex)
                return {};
        }
        return raw.toLower();
    }
    return {};
}

} // namespace quesail
