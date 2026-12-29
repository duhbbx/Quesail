// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <optional>

namespace quesail {

enum class UpdateChannel { Stable, Beta };

QString updateChannelKey(UpdateChannel channel);
UpdateChannel updateChannelFromKey(const QString &key);
QString updateChannelLabel(UpdateChannel channel);

struct ReleaseArtifact {
    QString platform; // macos, windows, linux, uos, kylin, harmonyos
    QString arch;     // arm64, x86_64, loong64, universal
    QString format;   // dmg, pkg, zip, exe, msi, deb, rpm, appimage, hap
    QString downloadUrl;
    QString sha256Hex;
    QString signatureHex;
    qint64 byteSize = 0;

    bool operator==(const ReleaseArtifact &other) const;
    bool operator!=(const ReleaseArtifact &other) const { return !(*this == other); }
};

struct ReleaseManifest {
    QString version;
    UpdateChannel channel = UpdateChannel::Stable;
    QString publishedAtIso;
    QString releaseNotes;
    QVector<ReleaseArtifact> artifacts;

    bool operator==(const ReleaseManifest &other) const;
    bool operator!=(const ReleaseManifest &other) const { return !(*this == other); }
};

struct UpdateCheckResult {
    bool hasUpdate = false;
    QString currentVersion;
    QString latestVersion;
    ReleaseManifest manifest;
    std::optional<ReleaseArtifact> matchedArtifact;
    QString error;
};

struct UpdateVerificationResult {
    bool sha256Valid = false;
    bool signatureFormatValid = false;
    bool signatureCryptographicValid = false;
    qint64 actualBytes = 0;
    QString actualSha256Hex;
    QString error;
};

struct UpdateInstallPlan {
    bool ready = false;
    QString stagedPackagePath;
    QString backupPath;
    QString targetPath;
    QStringList steps;
    QString error;
};

/**
 * @brief Compares two SemVer strings including pre-release suffixes (e.g. -beta.1).
 * @return -1 if a < b, 0 if a == b, 1 if a > b.
 */
int compareSemVer(const QString &a, const QString &b);

/**
 * @brief Parses a JSON release manifest into a ReleaseManifest struct.
 */
ReleaseManifest parseReleaseManifest(const QByteArray &jsonBytes, QString *error = nullptr);

/**
 * @brief Selects the best matching artifact for the requested platform and architecture.
 */
std::optional<ReleaseArtifact> selectArtifactForPlatform(const ReleaseManifest &manifest,
                                                         const QString &platform,
                                                         const QString &arch);

/**
 * @brief Evaluates whether an update is available for currentVersion on the requested channel/platform/arch.
 */
UpdateCheckResult evaluateUpdateAvailability(const QString &currentVersion,
                                             UpdateChannel channel,
                                             const QString &platform,
                                             const QString &arch,
                                             const QByteArray &manifestJson);

/**
 * @brief Streams a local file and verifies its SHA-256 digest and optional hex signature format.
 */
UpdateVerificationResult verifyFileSha256(const QString &filePath,
                                          const QString &expectedSha256Hex,
                                          const QString &signatureHex = {});

/**
 * @brief Cancellable variant of verifyFileSha256 for background worker threads.
 */
UpdateVerificationResult verifyFileSha256Cancellable(const QString &filePath,
                                                     const QString &expectedSha256Hex,
                                                     const QString &signatureHex,
                                                     const Cancellation &cancel);

/**
 * @brief Streams a local release artifact, verifies its SHA-256 digest, and cryptographically
 *        verifies the Ed25519 signature over the lowercase 64-char SHA-256 ASCII bytes.
 */
UpdateVerificationResult verifyReleaseArtifactCryptographic(const QString &filePath,
                                                          const QString &expectedSha256Hex,
                                                          const QString &signatureHex,
                                                          const QString &trustedEd25519PublicKeyHex,
                                                          const Cancellation &cancel = cancellation());

struct PackageManagerMetadata {
    QString version;
    QString macosArm64Sha256;
    QString windowsX64Sha256;
    QString linuxX64Sha256;
};

/**
 * @brief Renders a Homebrew Cask formula for Quesail matching the provided release metadata.
 */
QString renderHomebrewCaskFormula(const PackageManagerMetadata &meta);

/**
 * @brief Renders a Scoop manifest JSON document for Quesail matching the provided release metadata.
 */
QString renderScoopManifestJson(const PackageManagerMetadata &meta);

/**
 * @brief Builds a staged installation plan, blocking if unsaved drafts or active tasks remain.
 */
UpdateInstallPlan planUpdateInstall(const QString &stagedPackagePath,
                                    const QString &targetInstallPath,
                                    const QString &backupDir,
                                    bool hasUnsavedDrafts,
                                    bool hasRunningTasks);

/**
 * @brief Applies a validated UpdateInstallPlan by backing up targetPath and staging the new package.
 *        Automatically rolls back on staging failure.
 */
bool applyUpdateStage(const UpdateInstallPlan &plan, QString *error = nullptr);

/**
 * @brief Restores backupPath back to targetPath cleanly for file or directory bundles.
 */
bool rollbackUpdateStage(const UpdateInstallPlan &plan, QString *error = nullptr);

/**
 * @brief Detects the normalized platform key for the current host OS.
 */
QString currentUpdatePlatform();

/**
 * @brief Detects the normalized CPU architecture key for the current host.
 */
QString currentUpdateArch();

enum class AppInstallMode { Portable, SystemPackage, MacAppBundle, WindowsInstaller };

struct ChangelogReleaseEntry {
    QString version;
    QString tag;
    QString publishedAtIso;
    QString summaryMarkdown;
    QUrl htmlUrl;
    bool isPrerelease = false;
    bool isNewest = false;
};

struct SelfUpdateCommandSpec {
    QString program;
    QStringList arguments;
    QString helperScriptPath;
    QString helperScriptContent;
    bool requiresElevation = false;
    QString error;
};

/**
 * @brief Detects whether the running application is a portable folder, macOS app bundle,
 *        Windows installer installation, or read-only Linux system package.
 */
AppInstallMode detectCurrentInstallMode(const QString &appDirPath = {});

/**
 * @brief Detects the host Linux glibc version (e.g. "2.31", "2.34"), or empty on non-glibc platforms.
 */
QString detectLinuxGlibcVersion();

/**
 * @brief Selects the best release artifact for the host OS, arch, install mode, and Linux glibc baseline.
 */
std::optional<ReleaseArtifact> selectArtifactForHost(const ReleaseManifest &manifest,
                                                     const QString &platform,
                                                     const QString &arch,
                                                     AppInstallMode installMode,
                                                     const QString &linuxGlibcVersion = {});

/**
 * @brief Strips the trailing "## Download Matrix" section from GitHub release notes markdown.
 */
QString stripDownloadMatrixFromNotes(const QString &markdown);

/**
 * @brief Parses GitHub Releases API JSON array into changelog accordion entries.
 */
QVector<ChangelogReleaseEntry> parseGithubReleasesChangelog(const QByteArray &jsonBytes,
                                                            QString *error = nullptr);

/**
 * @brief Builds a detached self-update command specification and helper script for one-click apply.
 */
SelfUpdateCommandSpec buildSelfUpdateCommandSpec(const QString &stagedPackagePath,
                                                 const QString &currentAppPath,
                                                 AppInstallMode mode,
                                                 qint64 currentPid,
                                                 const QString &workDir);

/**
 * @brief Selects the highest-version manifest matching the requested release channel.
 */
std::optional<ReleaseManifest> selectLatestReleaseManifest(const QVector<ReleaseManifest> &manifests,
                                                           UpdateChannel channel);

struct UpdateReminderPolicy {
    QString skippedVersion;
    qint64 snoozedUntilEpochMs = 0;
    bool autoCheckEnabled = true;
};
bool shouldNotifyAboutUpdate(const QString &candidateVersion,
                             const UpdateReminderPolicy &policy,
                             qint64 nowEpochMs);
qint64 computeUpdateSnoozeDeadlineMs(qint64 nowEpochMs, int delayDays = 7);

struct UpdateTransferTimeouts {
    int connectTimeoutMs = 10000;
    int readTimeoutMs = 60000;
};
UpdateTransferTimeouts normalizeUpdateTransferTimeouts(const UpdateTransferTimeouts &raw);
QString formatManualUpdateCheckStatus(bool checkSucceeded,
                                      bool updateAvailable,
                                      const QString &latestVersion,
                                      const QString &errorText);
bool shouldPresentUpdateNoticeNonModally(bool userInActiveEditor);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::UpdateChannel)
Q_DECLARE_METATYPE(quesail::ReleaseArtifact)
Q_DECLARE_METATYPE(quesail::ReleaseManifest)
Q_DECLARE_METATYPE(quesail::UpdateCheckResult)
Q_DECLARE_METATYPE(quesail::UpdateVerificationResult)
Q_DECLARE_METATYPE(quesail::UpdateInstallPlan)
