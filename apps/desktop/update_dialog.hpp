#pragma once

#include "quesail/auto_updater.hpp"

#include <QDialog>
#include <QPointer>
#include <QThreadPool>

class QFile;
class QFrame;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QProgressBar;
class QScrollArea;
class QTextBrowser;
class QTimer;

namespace quesail::ui {
class Button;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * @brief Desktop dialog for checking signed release manifests, downloading and
 *        verifying matching packages off the GUI thread, and checking
 *        pre-install workspace safety.
 */
class UpdateDialog final : public QDialog {
    Q_OBJECT

public:
    UpdateDialog(const QString &currentVersion,
                 int dirtyTabCount,
                 int activeTaskCount,
                 QWidget *parent = nullptr);
    ~UpdateDialog() override;

    quesail::UpdateChannel selectedChannel() const;
    const quesail::UpdateCheckResult &lastCheckResult() const { return checkResult_; }
    const quesail::UpdateVerificationResult &lastVerificationResult() const { return verificationResult_; }
    const quesail::UpdateInstallPlan &lastInstallPlan() const { return installPlan_; }

    void loadManifestBytes(const QByteArray &bytes, const QString &sourceLabel);

private:
    void checkRemoteUpdates();
    void importLocalManifest();
    void downloadMatchedArtifact();
    void openDownloadPage();
    void openVerifiedInstaller();
    void selectAndVerifyPackage();
    void startPackageVerification(const QString &path);
    void refreshInstallPlan();
    void toggleAdvancedPanel();

    void applyManifestBytes(const QByteArray &bytes, const QString &sourceLabel);
    void renderReleaseNotes();
    void updateCheckBanner();
    void updateSafetyBadge();
    void updateActionButtons();
    void updateVerificationBadge(bool busy = false);
    void setBadgeStyle(QLabel *badge, const QString &text, const QString &kind);
    void cleanupActiveDownload(bool removePartFile);
    void cancelActiveWork();

    QString currentVersion_;
    QString platform_;
    QString arch_;
    int dirtyTabCount_ = 0;
    int activeTaskCount_ = 0;

    quesail::UpdateCheckResult checkResult_;
    quesail::UpdateVerificationResult verificationResult_;
    quesail::UpdateInstallPlan installPlan_;
    QByteArray lastManifestBytes_;
    QString lastManifestSource_;
    QString selectedPackagePath_;

    quesail::Cancellation cancel_;
    QThreadPool workerPool_;
    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    QPointer<QNetworkReply> activeDownloadReply_;
    QPointer<QTimer> downloadIdleTimer_;
    QFile *downloadFile_ = nullptr;
    QString downloadPartPath_;
    QString downloadFinalPath_;
    qint64 downloadedBytes_ = 0;
    bool downloadExceededLimit_ = false;
    bool downloadTimedOut_ = false;

    // Header / Channel / Check controls
    QScrollArea *scrollArea_ = nullptr;
    QWidget *scrollContent_ = nullptr;
    int collapsedHeight_ = 0;
    quesail::ui::Select *channelSelect_ = nullptr;
    quesail::ui::PushButton *checkUpdatesBtn_ = nullptr;
    QLabel *platformInfoLabel_ = nullptr;
    QLabel *checkStatusBadge_ = nullptr;
    QLabel *checkSummaryLabel_ = nullptr;
    QLabel *safetyBadge_ = nullptr;
    QFrame *safetyWarningBanner_ = nullptr;
    QLabel *safetyDetailLabel_ = nullptr;

    // Release notes & direct download/install controls
    quesail::ui::Button *toggleFullNotesButton_ = nullptr;
    QTextBrowser *releaseNotesView_ = nullptr;
    QString fullReleaseNotes_;
    QString summaryReleaseNotes_;
    QString renderedReleaseNotes_;
    bool showFullReleaseNotes_ = false;
    QLabel *artifactInfoLabel_ = nullptr;
    QProgressBar *downloadProgressBar_ = nullptr;
    QLabel *downloadStatusLabel_ = nullptr;
    quesail::ui::PushButton *downloadBtn_ = nullptr;
    quesail::ui::PushButton *openDownloadPageBtn_ = nullptr;
    quesail::ui::PushButton *openInstallerBtn_ = nullptr;

    // Collapsible offline & advanced verification section
    quesail::ui::PushButton *advancedToggleBtn_ = nullptr;
    QFrame *advancedPanel_ = nullptr;
    quesail::ui::TextInput *manifestUrlInput_ = nullptr;
    quesail::ui::PushButton *importManifestBtn_ = nullptr;
    quesail::ui::TextInput *expectedSha256Input_ = nullptr;
    quesail::ui::TextInput *expectedSignatureInput_ = nullptr;
    quesail::ui::TextInput *packagePathInput_ = nullptr;
    quesail::ui::PushButton *verifyPackageBtn_ = nullptr;
    QLabel *verificationBadge_ = nullptr;
    QLabel *verificationDetailLabel_ = nullptr;
    quesail::ui::PushButton *buildPlanBtn_ = nullptr;
    QPlainTextEdit *installPlanView_ = nullptr;

    quesail::ui::PushButton *closeBtn_ = nullptr;
};
