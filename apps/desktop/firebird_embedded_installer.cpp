// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_embedded_installer.hpp"

#include "driver_release_resolver.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/i18n.hpp"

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

QString findNestedBuildrootTar(const QString& dirPath, int depth = 0) {
    if (depth > 2)
        return {};
    const QDir dir(dirPath);
    if (!dir.exists())
        return {};
    const QString direct = dir.filePath(QStringLiteral("buildroot.tar.gz"));
    if (QFileInfo(direct).isFile())
        return direct;
    const QStringList subDirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (int i = 0; i < int(subDirs.size()); ++i) {
        const QString found = findNestedBuildrootTar(dir.filePath(subDirs.at(i)), depth + 1);
        if (!found.isEmpty())
            return found;
    }
    return {};
}

QString findRuntimeRootRecursive(const QString& dirPath, int depth) {
    if (depth > 3)
        return {};
    const QDir dir(dirPath);
    if (!dir.exists())
        return {};
    if (quesail::probeFirebirdEmbeddedRuntime(dirPath).available)
        return QFileInfo(dirPath).absoluteFilePath();
    const QStringList subDirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (int i = 0; i < int(subDirs.size()); ++i) {
        const QString found = findRuntimeRootRecursive(dir.filePath(subDirs.at(i)), depth + 1);
        if (!found.isEmpty())
            return found;
    }
    return {};
}

bool extractArchiveToPayload(const QString& archivePath,
                             const QString& assetName,
                             const QString& payloadDir,
                             const std::shared_ptr<std::atomic_bool>& cancel,
                             QString* errorOut) {
    const QString lower = assetName.toLower();
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (lower.endsWith(QStringLiteral(".pkg"))) {
#if defined(Q_OS_MACOS)
        const QString pkgutil = QStringLiteral("/usr/sbin/pkgutil");
        if (!QFileInfo(pkgutil).isExecutable()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("系统缺少 pkgutil，无法展开 Firebird 安装包。"));
            return false;
        }
        return runProcessChecked(pkgutil, QStringList{QStringLiteral("--expand-full"), archivePath, payloadDir},
                                 env, cancel, 120000, errorOut);
#else
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("当前平台不支持展开 .pkg 安装包。"));
        return false;
#endif
    }

    if (!QDir().mkpath(payloadDir)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建临时解压目录。"));
        return false;
    }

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
                *errorOut = quesail::trText(QStringLiteral("系统缺少 tar 或 PowerShell，无法解压 Firebird 压缩包。"));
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
                *errorOut = quesail::trText(QStringLiteral("系统缺少 unzip，无法解压 Firebird 压缩包。"));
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
            *errorOut = quesail::trText(QStringLiteral("系统缺少 tar，无法解压 Firebird 组件包。"));
        return false;
    }
    if (!runProcessChecked(tar, QStringList{QStringLiteral("-xzf"), archivePath,
                                            QStringLiteral("--no-same-owner"),
                                            QStringLiteral("-C"), payloadDir},
                           env, cancel, 120000, errorOut)) {
        return false;
    }
    const QString buildroot = findNestedBuildrootTar(payloadDir);
    if (!buildroot.isEmpty()) {
        const QString rootDest = QDir(payloadDir).filePath(QStringLiteral("root"));
        if (!QDir().mkpath(rootDest)) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("无法创建 Firebird 解压根目录。"));
            return false;
        }
        if (!runProcessChecked(tar, QStringList{QStringLiteral("-xzf"), buildroot,
                                                QStringLiteral("--no-same-owner"),
                                                QStringLiteral("-C"), rootDest},
                               env, cancel, 120000, errorOut)) {
            return false;
        }
    }
    return true;
}

#if defined(Q_OS_MACOS)
QString findMacTool(const QString& name) {
    const QString direct = QStringLiteral("/usr/bin/") + name;
    if (QFileInfo(direct).isExecutable())
        return direct;
    QProcess proc;
    proc.start(QStringLiteral("/usr/bin/xcrun"), QStringList{QStringLiteral("-f"), name});
    if (proc.waitForStarted(3000) && proc.waitForFinished(5000) && proc.exitCode() == 0) {
        const QString found = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (QFileInfo(found).isExecutable())
            return found;
    }
    return {};
}
#endif

} // namespace

QUrl resolveFirebirdDownloadUrl(const QUrl& officialUrl, const DriverMirrorSettings& mirror) {
    if (!officialUrl.isValid() || mirror.source == DriverDownloadSource::OfficialGitHub)
        return officialUrl;
    QString prefix = mirror.releaseMirrorPrefix.trimmed();
    while (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return officialUrl;
    const QUrl parsedPrefix(prefix, QUrl::StrictMode);
    if (!parsedPrefix.isValid() ||
        (parsedPrefix.scheme() != QStringLiteral("https") && parsedPrefix.scheme() != QStringLiteral("http")) ||
        parsedPrefix.host().isEmpty() || !parsedPrefix.userInfo().isEmpty() ||
        parsedPrefix.hasQuery() || parsedPrefix.hasFragment()) {
        return officialUrl;
    }
    const QString raw = officialUrl.toString(QUrl::FullyEncoded);
    const QString fbPrefix = QStringLiteral("https://github.com/FirebirdSQL/firebird/releases/download/");
    if (!raw.startsWith(fbPrefix))
        return officialUrl;
    const QString suffix = raw.mid(int(fbPrefix.size()));
    if (prefix.endsWith(QStringLiteral("/github.com")))
        return QUrl(prefix + QStringLiteral("/FirebirdSQL/firebird/releases/download/") + suffix);
    if (prefix.endsWith(QStringLiteral("/releases/download")))
        return officialUrl;
    return QUrl(prefix + QLatin1Char('/') + raw);
}

QString findFirebirdRuntimeRootInPayload(const QString& payloadDir) {
    const QStringList preferredRels = {
        QStringLiteral("Firebird.pkg/Payload/Versions/A/Resources"),
        QStringLiteral("Payload/Versions/A/Resources"),
        QStringLiteral("root/opt/firebird"),
        QStringLiteral("opt/firebird"),
    };
    const QDir base(payloadDir);
    if (quesail::probeFirebirdEmbeddedRuntime(payloadDir).available)
        return QFileInfo(payloadDir).absoluteFilePath();
    for (int i = 0; i < int(preferredRels.size()); ++i) {
        const QString cand = base.filePath(preferredRels.at(i));
        if (quesail::probeFirebirdEmbeddedRuntime(cand).available)
            return QFileInfo(cand).absoluteFilePath();
    }
    return findRuntimeRootRecursive(payloadDir, 0);
}

bool relocateFirebirdMacosDylibs(const QString& runtimeRoot, QString* errorOut) {
#if defined(Q_OS_MACOS)
    const QString installNameTool = findMacTool(QStringLiteral("install_name_tool"));
    const QString codesign = findMacTool(QStringLiteral("codesign"));
    if (installNameTool.isEmpty() || codesign.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("系统缺少 install_name_tool 或 codesign，无法重定位 Firebird 动态库。"));
        return false;
    }

    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QDir root(runtimeRoot);
    const QString fbClient = root.filePath(QStringLiteral("lib/libfbclient.dylib"));
    if (!QFileInfo(fbClient).isFile()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Firebird 运行时缺少 lib/libfbclient.dylib。"));
        return false;
    }

    if (!runProcessChecked(installNameTool,
                           QStringList{QStringLiteral("-id"), QStringLiteral("@rpath/lib/libfbclient.dylib"),
                                       QStringLiteral("-change"), QStringLiteral("@rpath/lib/libtommath.dylib"),
                                       QStringLiteral("@loader_path/libtommath.dylib"), fbClient},
                           env, nullptr, 15000, errorOut)) {
        return false;
    }

    QStringList toSign;
    const QDir libDir(root.filePath(QStringLiteral("lib")));
    const QFileInfoList libFiles = libDir.entryInfoList(QStringList{QStringLiteral("*.dylib")}, QDir::Files | QDir::NoSymLinks);
    for (int i = 0; i < int(libFiles.size()); ++i)
        toSign.append(libFiles.at(i).absoluteFilePath());

    const QStringList pluginDirs = {QStringLiteral("plugins"), QStringLiteral("intl")};
    const QStringList rewriteLibs = {
        QStringLiteral("libfbclient.dylib"),
        QStringLiteral("libtommath.dylib"),
        QStringLiteral("libtomcrypt.dylib"),
    };
    for (int d = 0; d < int(pluginDirs.size()); ++d) {
        const QDir subDir(root.filePath(pluginDirs.at(d)));
        if (!subDir.exists())
            continue;
        const QFileInfoList files = subDir.entryInfoList(QStringList{QStringLiteral("*.dylib")}, QDir::Files | QDir::NoSymLinks);
        for (int i = 0; i < int(files.size()); ++i) {
            const QString filePath = files.at(i).absoluteFilePath();
            QStringList args;
            for (int l = 0; l < int(rewriteLibs.size()); ++l) {
                const QString libName = rewriteLibs.at(l);
                args << QStringLiteral("-change")
                     << (QStringLiteral("@rpath/lib/") + libName)
                     << (QStringLiteral("@loader_path/../lib/") + libName);
            }
            args << filePath;
            if (!runProcessChecked(installNameTool, args, env, nullptr, 15000, errorOut))
                return false;
            toSign.append(filePath);
        }
    }

    for (int i = 0; i < int(toSign.size()); ++i) {
        if (!runProcessChecked(codesign, QStringList{QStringLiteral("--force"), QStringLiteral("--sign"),
                                                     QStringLiteral("-"), toSign.at(i)},
                               env, nullptr, 15000, errorOut)) {
            return false;
        }
    }
    return true;
#else
    Q_UNUSED(runtimeRoot);
    Q_UNUSED(errorOut);
    return true;
#endif
}

bool installFirebirdEmbeddedFromArchive(const QString& archivePath,
                                        const QString& assetName,
                                        const QByteArray& expectedSha256,
                                        const QString& targetDir,
                                        const std::shared_ptr<std::atomic_bool>& cancel,
                                        const std::function<void(const QString&)>& onStatus,
                                        QString* errorOut) {
    auto report = [&](const QString& text) {
        if (onStatus)
            onStatus(text);
    };
    if (cancel && cancel->load()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
        return false;
    }

    report(quesail::trText(QStringLiteral("正在校验 Firebird 安装包 SHA-256 摘要")));
    bool hashOk = false;
    const QString actualHex = computeSha256HexFile(archivePath, cancel, &hashOk);
    if (cancel && cancel->load()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
        return false;
    }
    if (!hashOk || actualHex.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法读取已下载的 Firebird 安装包。"));
        return false;
    }
    if (!expectedSha256.isEmpty()) {
        const QString expectedHex = QString::fromLatin1(expectedSha256.toHex()).toLower();
        if (actualHex != expectedHex) {
            if (errorOut) {
                *errorOut = quesail::trText(QStringLiteral("Firebird 安装包 SHA-256 校验失败（期望 %1，实际 %2）。"))
                                .arg(expectedHex, actualHex);
            }
            return false;
        }
    }

    const QString targetParent = QFileInfo(targetDir).absolutePath();
    if (targetParent.isEmpty() || !QDir().mkpath(targetParent)) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法创建 Firebird 运行时存储目录。"));
        return false;
    }
    QTemporaryDir extractTemp(targetParent + QStringLiteral("/.fb-extract-XXXXXX"));
    if (!extractTemp.isValid()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法创建临时解压目录。"));
        return false;
    }

    report(quesail::trText(QStringLiteral("正在解压 Firebird 5 Embedded 运行时")));
    const QString payloadDir = extractTemp.filePath(QStringLiteral("payload"));
    if (!extractArchiveToPayload(archivePath, assetName, payloadDir, cancel, errorOut))
        return false;

    const QString runtimeRoot = findFirebirdRuntimeRootInPayload(payloadDir);
    if (runtimeRoot.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("安装包中未找到完整的 Firebird Embedded 运行时（缺少 libfbclient 或 Engine13）。"));
        return false;
    }

#if defined(Q_OS_MACOS)
    report(quesail::trText(QStringLiteral("正在重定位并签名 Firebird 动态库")));
    if (!relocateFirebirdMacosDylibs(runtimeRoot, errorOut))
        return false;
#endif

    if (cancel && cancel->load()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("已取消下载安装。"));
        return false;
    }

    const QString backupDir = targetDir + QStringLiteral(".bak");
    bool movedOld = false;
    if (QFileInfo::exists(targetDir)) {
        removeDirQuiet(backupDir);
        if (!QDir().rename(targetDir, backupDir)) {
            if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法替换旧版 Firebird 运行时目录，请检查权限或关闭占用连接。"));
            return false;
        }
        movedOld = true;
    }
    if (!QDir().rename(runtimeRoot, targetDir)) {
        if (movedOld)
            QDir().rename(backupDir, targetDir);
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("无法写入 Firebird 运行时目录，请检查权限。"));
        return false;
    }
    if (movedOld)
        removeDirQuiet(backupDir);

    const auto probe = quesail::probeFirebirdEmbeddedRuntime(targetDir);
    if (!probe.available) {
        if (errorOut) *errorOut = probe.detail;
        return false;
    }
    return true;
}

FirebirdEmbeddedInstaller::FirebirdEmbeddedInstaller(QObject* parent)
    : QObject(parent),
      network_(new QNetworkAccessManager(this)) {}

FirebirdEmbeddedInstaller::~FirebirdEmbeddedInstaller() {
    cancel();
}

void FirebirdEmbeddedInstaller::start() {
    if (running_)
        return;

    const auto spec = quesail::driverDownload(quesail::DriverPackage::FirebirdEmbedded);
    const QString targetDir = quesail::driverPackageDirectory(quesail::DriverPackage::FirebirdEmbedded);
    if (spec.asset.isEmpty() || !spec.url.isValid() || targetDir.isEmpty()) {
        emit finished(false, QString{}, quesail::trText(QStringLiteral("当前平台暂不支持自动下载 Firebird Embedded。")));
        return;
    }
    const QString parentDir = QFileInfo(targetDir).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        emit finished(false, QString{}, quesail::trText(QStringLiteral("无法创建 Firebird 运行时存储目录。")));
        return;
    }

    stageDir_.reset(new QTemporaryDir(parentDir + QStringLiteral("/.fb-dl-XXXXXX")));
    if (!stageDir_->isValid()) {
        emit finished(false, QString{}, quesail::trText(QStringLiteral("无法创建临时下载目录。")));
        return;
    }
    const QString stagedPath = stageDir_->filePath(spec.asset);
    saveFile_.reset(new QSaveFile(stagedPath));
    if (!saveFile_->open(QIODevice::WriteOnly)) {
        emit finished(false, QString{}, quesail::trText(QStringLiteral("无法写入临时下载文件。")));
        return;
    }

    ++generation_;
    cancelFlag_ = std::make_shared<std::atomic_bool>(false);
    running_ = true;
    downloadedBytes_ = 0;

    const QUrl downloadUrl = resolveFirebirdDownloadUrl(spec.url, loadDriverMirrorSettings());
    emit progressChanged(0, quesail::trText(QStringLiteral("正在从 %1 下载 %2")).arg(downloadUrl.host(), spec.asset));

    const quint64 gen = generation_;
    QNetworkReply* reply = createDriverNetworkReply(network_, downloadUrl, 120000);
    reply_ = reply;

    const auto consume = [this, reply, gen, spec] {
        if (gen != generation_ || !saveFile_)
            return;
        const QByteArray chunk = reply->readAll();
        downloadedBytes_ += chunk.size();
        if (downloadedBytes_ > spec.maxBytes || saveFile_->write(chunk) != chunk.size())
            reply->abort();
    };

    connect(reply, &QIODevice::readyRead, this, consume);
    connect(reply, &QNetworkReply::downloadProgress, this, [this, gen, spec](qint64 received, qint64 total) {
        if (gen != generation_ || !running_)
            return;
        const QLocale loc;
        if (total > 0 && total <= spec.maxBytes) {
            const int pct = int((received * 100) / total);
            emit progressChanged(pct, quesail::trText(QStringLiteral("正在下载 %1（%2 / %3）"))
                                          .arg(spec.asset, loc.formattedDataSize(received), loc.formattedDataSize(total)));
        } else if (received > 0) {
            emit progressChanged(-1, quesail::trText(QStringLiteral("正在下载 %1（已接收 %2）"))
                                         .arg(spec.asset, loc.formattedDataSize(received)));
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, consume, gen, spec, stagedPath, targetDir] {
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
        if (netErr != QNetworkReply::NoError || downloadedBytes_ > spec.maxBytes) {
            if (saveFile_) {
                saveFile_->cancelWriting();
                saveFile_.reset();
            }
            finish(false, QString{}, quesail::trText(QStringLiteral("Firebird Embedded 下载失败：%1")).arg(errStr));
            return;
        }
        if (!saveFile_ || !saveFile_->commit()) {
            finish(false, QString{}, quesail::trText(QStringLiteral("无法保存已下载的 Firebird 安装包。")));
            return;
        }
        saveFile_.reset();

        emit progressChanged(-1, quesail::trText(QStringLiteral("下载完成，正在校验并安装 Firebird 5 Embedded")));
        QPointer<FirebirdEmbeddedInstaller> guard(this);
        const auto cancelFlag = cancelFlag_;
        std::thread([guard, gen, cancelFlag, stagedPath, spec, targetDir]() {
            bool ok = false;
            QString errMsg;
            try {
                ok = installFirebirdEmbeddedFromArchive(
                    stagedPath,
                    spec.asset,
                    spec.sha256,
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
                errMsg = quesail::trText(QStringLiteral("安装 Firebird Embedded 时发生未知错误。"));
            }
            if (!guard)
                return;
            QMetaObject::invokeMethod(guard.data(), [guard, gen, ok, targetDir, errMsg]() {
                if (!guard || guard->generation_ != gen)
                    return;
                if (ok) {
                    guard->finish(true, targetDir,
                                  quesail::trText(QStringLiteral("Firebird 5 Embedded 已完成校验并安装。")));
                } else {
                    guard->finish(false, QString{}, errMsg);
                }
            }, Qt::QueuedConnection);
        }).detach();
    });
}

void FirebirdEmbeddedInstaller::cancel() {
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

void FirebirdEmbeddedInstaller::finish(bool ok, const QString& rootDir, const QString& message) {
    if (saveFile_) {
        saveFile_->cancelWriting();
        saveFile_.reset();
    }
    stageDir_.reset();
    running_ = false;
    emit finished(ok, rootDir, message);
}

} // namespace quesail::ui
