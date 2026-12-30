// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlcipher_installer.hpp"

#include "driver_release_resolver.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sqlite_ops.hpp"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

#include <thread>

namespace quesail::ui {
namespace {

bool runProcessChecked(const QString& program,
                       const QStringList& args,
                       const QProcessEnvironment& env,
                       const std::shared_ptr<std::atomic_bool>& cancel,
                       int timeoutMs,
                       QString* errorOut) {
    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法启动工具 %1：%2")).arg(program, proc.errorString());
        return false;
    }
    const QDeadlineTimer deadline(timeoutMs);
    while (proc.state() != QProcess::NotRunning) {
        if (cancel && cancel->load()) {
            proc.kill();
            proc.waitForFinished(1000);
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
            return false;
        }
        if (deadline.hasExpired()) {
            proc.kill();
            proc.waitForFinished(1000);
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("执行工具 %1 超时。")).arg(program);
            return false;
        }
        proc.waitForFinished(100);
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        if (errorOut) {
            *errorOut = err.isEmpty()
                ? quesail::trText(QStringLiteral("执行工具 %1 失败（退出码 %2）。")).arg(program).arg(proc.exitCode())
                : err;
        }
        return false;
    }
    return true;
}

bool removeDirQuiet(const QString& path) {
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    return QDir(path).removeRecursively();
}

bool extractArchive(const QString& archivePath,
                    const QString& assetName,
                    const QString& payloadDir,
                    const std::shared_ptr<std::atomic_bool>& cancel,
                    QString* errorOut) {
    if (!QDir().mkpath(payloadDir)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建临时解压目录。"));
        return false;
    }
    const QString lower = assetName.toLower();
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (lower.endsWith(QStringLiteral(".zip"))) {
#if defined(Q_OS_WIN)
        const QString system32 = qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32");
        const QString tar = QStandardPaths::findExecutable(QStringLiteral("tar.exe"), QStringList{system32});
        if (!tar.isEmpty()) {
            return runProcessChecked(tar, QStringList{QStringLiteral("-xf"), archivePath, QStringLiteral("-C"), payloadDir},
                                     env, cancel, 120000, errorOut);
        }
        QString ps = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"),
                                                    QStringList{system32 + QStringLiteral("/WindowsPowerShell/v1.0")});
        if (ps.isEmpty())
            ps = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"));
        if (ps.isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("系统缺少 tar 或 PowerShell，无法解压 SQLCipher 驱动包。"));
            return false;
        }
        QProcessEnvironment psEnv = env;
        psEnv.insert(QStringLiteral("QUESAIL_ZIP"), QDir::toNativeSeparators(archivePath));
        psEnv.insert(QStringLiteral("QUESAIL_DEST"), QDir::toNativeSeparators(payloadDir));
        return runProcessChecked(
            ps,
            QStringList{
                QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                QStringLiteral("-Command"),
                QStringLiteral("Expand-Archive -LiteralPath $env:QUESAIL_ZIP -DestinationPath $env:QUESAIL_DEST -Force"),
            },
            psEnv, cancel, 120000, errorOut);
#else
        const QString unzip = QStandardPaths::findExecutable(QStringLiteral("unzip"));
        if (unzip.isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("系统缺少 unzip，无法解压 SQLCipher 驱动包。"));
            return false;
        }
        return runProcessChecked(unzip, QStringList{QStringLiteral("-q"), archivePath, QStringLiteral("-d"), payloadDir},
                                 env, cancel, 120000, errorOut);
#endif
    }

    const QString tar = QStandardPaths::findExecutable(QStringLiteral("tar"),
                                                       QStringList{QStringLiteral("/usr/bin"), QStringLiteral("/bin")});
    if (tar.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("系统缺少 tar，无法解压 SQLCipher 驱动包。"));
        return false;
    }
    return runProcessChecked(tar, QStringList{QStringLiteral("-xzf"), archivePath,
                                            QStringLiteral("--no-same-owner"),
                                            QStringLiteral("-C"), payloadDir},
                           env, cancel, 120000, errorOut);
}

QString findLibRecursive(const QString& rootCanonical,
                         const QString& dirPath,
                         const QStringList& names,
                         int depth) {
    if (depth > 3)
        return {};
    const QDir dir(dirPath);
    if (!dir.exists())
        return {};
    for (int i = 0; i < int(names.size()); ++i) {
        const QFileInfo fi(dir.filePath(names.at(i)));
        if (fi.isFile()) {
            const QString canon = fi.canonicalFilePath();
            if (!canon.isEmpty() && !rootCanonical.isEmpty() &&
                canon.startsWith(rootCanonical + QLatin1Char('/'))) {
                return canon;
            }
        }
    }
    const QStringList subDirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (int i = 0; i < int(subDirs.size()); ++i) {
        const QString found = findLibRecursive(rootCanonical, dir.filePath(subDirs.at(i)), names, depth + 1);
        if (!found.isEmpty())
            return found;
    }
    return {};
}

bool copyDirectoryFiles(const QString& srcDir, const QString& destDir, QString* errorOut) {
    if (!QDir().mkpath(destDir)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建 SQLCipher 驱动安装目录。"));
        return false;
    }
    const QDir src(srcDir);
    const QString srcCanon = src.canonicalPath();
    const QFileInfoList entries = src.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (int i = 0; i < int(entries.size()); ++i) {
        const QFileInfo& info = entries.at(i);
        const QString canon = info.canonicalFilePath();
        if (canon.isEmpty() || srcCanon.isEmpty() || !canon.startsWith(srcCanon + QLatin1Char('/')))
            continue;
        const QString dst = QDir(destDir).filePath(info.fileName());
        if (QFileInfo::exists(dst))
            QFile::remove(dst);
        if (!QFile::copy(canon, dst)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("无法复制驱动文件：%1")).arg(info.fileName());
            return false;
        }
    }
    return true;
}

} // namespace

QString findSqlCipherLibraryInPayload(const QString& payloadDir) {
    const QString rootCanon = QDir(payloadDir).canonicalPath();
    if (rootCanon.isEmpty())
        return {};
    const QStringList names = {
        quesail::sqlCipherPackageLibraryName(),
#if defined(Q_OS_MACOS)
        QStringLiteral("libsqlcipher.dylib"),
#elif defined(Q_OS_WIN)
        QStringLiteral("sqlcipher.dll"),
        QStringLiteral("libsqlcipher.dll"),
#else
        QStringLiteral("libsqlcipher.so"),
        QStringLiteral("libsqlcipher.so.0"),
#endif
    };
    return findLibRecursive(rootCanon, payloadDir, names, 0);
}

bool installSqlCipherFromArchive(const QString& archivePath,
                                 const QString& assetName,
                                 const QByteArray& expectedSha256,
                                 const QString& targetDir,
                                 const std::shared_ptr<std::atomic_bool>& cancel,
                                 const std::function<void(const QString&)>& onStatus,
                                 QString* errorOut) {
    if (cancel && cancel->load()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
        return false;
    }

    if (!expectedSha256.isEmpty()) {
        if (onStatus)
            onStatus(quesail::trText(QStringLiteral("正在校验 SQLCipher 驱动包 SHA-256")));
        bool hashOk = false;
        const QString actualHex = computeSha256HexFile(archivePath, cancel, &hashOk);
        if (cancel && cancel->load()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
            return false;
        }
        if (!hashOk || actualHex.compare(QString::fromLatin1(expectedSha256.toHex()), Qt::CaseInsensitive) != 0) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("SQLCipher 驱动包 SHA-256 校验失败，已拒绝安装。"));
            return false;
        }
    }

    const QString parentDir = QFileInfo(targetDir).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建 SQLCipher 驱动存储目录。"));
        return false;
    }

    QTemporaryDir workDir(parentDir + QStringLiteral("/.sc-install-XXXXXX"));
    if (!workDir.isValid()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建临时解压目录。"));
        return false;
    }

    if (onStatus)
        onStatus(quesail::trText(QStringLiteral("正在解压 SQLCipher 驱动包")));
    const QString payloadDir = workDir.filePath(QStringLiteral("payload"));
    if (!extractArchive(archivePath, assetName, payloadDir, cancel, errorOut))
        return false;

    const QString libFile = findSqlCipherLibraryInPayload(payloadDir);
    if (libFile.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("压缩包内未找到适用于当前平台的 SQLCipher 动态库。"));
        return false;
    }

    if (cancel && cancel->load()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
        return false;
    }

    const QString stagedInstallDir = workDir.filePath(QStringLiteral("staged"));
    if (!copyDirectoryFiles(QFileInfo(libFile).absolutePath(), stagedInstallDir, errorOut))
        return false;

    // Also keep top-level LICENSE / manifest.json if the library lived in a subdirectory.
    const QStringList metaFiles = {QStringLiteral("LICENSE"), QStringLiteral("manifest.json")};
    for (int i = 0; i < int(metaFiles.size()); ++i) {
        const QString srcMeta = QDir(payloadDir).filePath(metaFiles.at(i));
        const QString dstMeta = QDir(stagedInstallDir).filePath(metaFiles.at(i));
        if (QFileInfo(srcMeta).isFile() && !QFileInfo::exists(dstMeta))
            QFile::copy(srcMeta, dstMeta);
    }

    const QString backupDir = targetDir + QStringLiteral(".bak-") + QUuid::createUuid().toString(QUuid::Id128);
    bool movedOld = false;
    if (QFileInfo::exists(targetDir)) {
        removeDirQuiet(backupDir);
        if (!QDir().rename(targetDir, backupDir)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("无法替换旧版本 SQLCipher 驱动目录，请检查文件占用或权限。"));
            return false;
        }
        movedOld = true;
    }

    if (!QDir().rename(stagedInstallDir, targetDir)) {
        if (movedOld)
            QDir().rename(backupDir, targetDir);
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法激活 SQLCipher 驱动目录，请检查权限。"));
        return false;
    }
    if (movedOld)
        removeDirQuiet(backupDir);

    if (quesail::sqliteCipherProbeLibrary(targetDir).isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("SQLCipher 驱动安装后校验失败。"));
        return false;
    }
    return true;
}

SqlCipherInstaller::SqlCipherInstaller(QObject* parent)
    : QObject(parent),
      network_(new QNetworkAccessManager(this)) {}

SqlCipherInstaller::~SqlCipherInstaller() {
    cancel();
}

void SqlCipherInstaller::start() {
    if (running_)
        return;

    const auto spec = quesail::driverDownload(quesail::DriverPackage::SqlCipher);
    const QString targetDir = quesail::driverPackageDirectory(quesail::DriverPackage::SqlCipher);
    if (spec.asset.isEmpty() || targetDir.isEmpty()) {
        emit finished(false, QString{}, quesail::trText(QStringLiteral("当前平台暂不支持自动下载 SQLCipher 驱动。")));
        return;
    }

    ++generation_;
    cancelFlag_ = std::make_shared<std::atomic_bool>(false);
    running_ = true;
    downloadedBytes_ = 0;

    const quint64 gen = generation_;
    const DriverMirrorSettings mirror = loadDriverMirrorSettings();
    emit progressChanged(-1, quesail::trText(QStringLiteral("正在解析 SQLCipher 驱动下载地址")));

    resolveDriverReleaseAsset(
        this,
        [this](const QUrl& url) -> QNetworkReply* {
            QNetworkReply* r = createDriverNetworkReply(network_, url, 30000);
            reply_ = r;
            return r;
        },
        [this, gen]() {
            return gen != generation_ || !running_;
        },
        [this]() {
            reply_ = nullptr;
        },
        quesail::DriverPackage::SqlCipher,
        spec,
        mirror,
        [this, gen, targetDir](quesail::DriverDownload resolved) {
            if (gen != generation_ || !running_)
                return;
            beginDownload(resolved.url, resolved.asset, resolved.sha256, resolved.maxBytes, targetDir);
        },
        [this, gen](const QString& errorMessage) {
            if (gen != generation_ || !running_)
                return;
            finish(false, QString{}, errorMessage);
        },
        [this, gen](const QString& statusMessage) {
            if (gen != generation_ || !running_)
                return;
            emit progressChanged(-1, statusMessage);
        });
}

void SqlCipherInstaller::beginDownload(const QUrl& downloadUrl,
                                       const QString& assetName,
                                       const QByteArray& expectedSha256,
                                       qint64 maxBytes,
                                       const QString& targetDir) {
    const QString parentDir = QFileInfo(targetDir).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        finish(false, QString{}, quesail::trText(QStringLiteral("无法创建 SQLCipher 驱动存储目录。")));
        return;
    }

    stageDir_.reset(new QTemporaryDir(parentDir + QStringLiteral("/.sc-dl-XXXXXX")));
    if (!stageDir_->isValid()) {
        finish(false, QString{}, quesail::trText(QStringLiteral("无法创建临时下载目录。")));
        return;
    }
    const QString stagedPath = stageDir_->filePath(assetName);
    saveFile_.reset(new QSaveFile(stagedPath));
    if (!saveFile_->open(QIODevice::WriteOnly)) {
        finish(false, QString{}, quesail::trText(QStringLiteral("无法写入临时下载文件。")));
        return;
    }

    downloadedBytes_ = 0;
    const quint64 gen = generation_;
    emit progressChanged(0, quesail::trText(QStringLiteral("正在从 %1 下载 %2")).arg(downloadUrl.host(), assetName));

    QNetworkReply* reply = createDriverNetworkReply(network_, downloadUrl, 120000);
    reply_ = reply;

    const auto consume = [this, reply, gen, maxBytes] {
        if (gen != generation_ || !saveFile_)
            return;
        const QByteArray chunk = reply->readAll();
        downloadedBytes_ += chunk.size();
        if (downloadedBytes_ > maxBytes || saveFile_->write(chunk) != chunk.size())
            reply->abort();
    };

    connect(reply, &QIODevice::readyRead, this, consume);
    connect(reply, &QNetworkReply::downloadProgress, this, [this, gen, assetName, maxBytes](qint64 received, qint64 total) {
        if (gen != generation_ || !running_)
            return;
        const QLocale loc;
        if (total > 0 && total <= maxBytes) {
            const int pct = int((received * 100) / total);
            emit progressChanged(pct, quesail::trText(QStringLiteral("正在下载 %1（%2 / %3）"))
                                          .arg(assetName, loc.formattedDataSize(received), loc.formattedDataSize(total)));
        } else if (received > 0) {
            emit progressChanged(-1, quesail::trText(QStringLiteral("正在下载 %1（已接收 %2）"))
                                         .arg(assetName, loc.formattedDataSize(received)));
        }
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, consume, gen, assetName, expectedSha256, maxBytes, stagedPath, targetDir] {
        if (gen != generation_) {
            reply->deleteLater();
            return;
        }
        if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() > 0)
            consume();
        const auto netErr = reply->error();
        const QString errStr = reply->errorString();
        reply_ = nullptr;
        reply->deleteLater();

        if (cancelFlag_ && cancelFlag_->load()) {
            finish(false, QString{}, quesail::trText(QStringLiteral("已取消下载安装。")));
            return;
        }
        if (netErr != QNetworkReply::NoError || downloadedBytes_ > maxBytes) {
            if (saveFile_) {
                saveFile_->cancelWriting();
                saveFile_.reset();
            }
            finish(false, QString{}, quesail::trText(QStringLiteral("SQLCipher 驱动下载失败：%1")).arg(errStr));
            return;
        }
        if (!saveFile_ || !saveFile_->commit()) {
            finish(false, QString{}, quesail::trText(QStringLiteral("无法保存已下载的 SQLCipher 驱动包。")));
            return;
        }
        saveFile_.reset();

        emit progressChanged(-1, quesail::trText(QStringLiteral("下载完成，正在校验并安装 SQLCipher 驱动")));
        QPointer<SqlCipherInstaller> guard(this);
        const auto cancelFlag = cancelFlag_;
        std::thread([guard, gen, cancelFlag, stagedPath, assetName, expectedSha256, targetDir]() {
            bool ok = false;
            QString errMsg;
            try {
                ok = installSqlCipherFromArchive(
                    stagedPath,
                    assetName,
                    expectedSha256,
                    targetDir,
                    cancelFlag,
                    [guard, gen, cancelFlag](const QString& statusText) {
                        if (!guard || (cancelFlag && cancelFlag->load()))
                            return;
                        QMetaObject::invokeMethod(guard.data(), [guard, gen, statusText]() {
                            if (guard && guard->generation_ == gen && guard->running_)
                                emit guard->progressChanged(-1, statusText);
                        }, Qt::QueuedConnection);
                    },
                    &errMsg);
            } catch (const std::exception& ex) {
                ok = false;
                errMsg = QString::fromUtf8(ex.what());
            } catch (...) {
                ok = false;
                errMsg = quesail::trText(QStringLiteral("安装 SQLCipher 驱动时发生未知错误。"));
            }
            if (!guard)
                return;
            const QString installedLib = ok ? quesail::sqliteCipherProbeLibrary(targetDir) : QString{};
            QMetaObject::invokeMethod(guard.data(), [guard, gen, ok, installedLib, errMsg]() {
                if (!guard || guard->generation_ != gen)
                    return;
                if (ok) {
                    guard->finish(true, installedLib,
                                  quesail::trText(QStringLiteral("SQLCipher 驱动已完成校验并安装。")));
                } else {
                    guard->finish(false, QString{}, errMsg);
                }
            }, Qt::QueuedConnection);
        }).detach();
    });
}

void SqlCipherInstaller::cancel() {
    if (!running_)
        return;
    ++generation_;
    if (cancelFlag_)
        cancelFlag_->store(true);
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (saveFile_) {
        saveFile_->cancelWriting();
        saveFile_.reset();
    }
    stageDir_.reset();
    running_ = false;
    emit finished(false, QString{}, quesail::trText(QStringLiteral("已取消下载安装。")));
}

void SqlCipherInstaller::finish(bool ok, const QString& libPath, const QString& message) {
    if (saveFile_) {
        saveFile_->cancelWriting();
        saveFile_.reset();
    }
    stageDir_.reset();
    running_ = false;
    emit finished(ok, libPath, message);
}

} // namespace quesail::ui
