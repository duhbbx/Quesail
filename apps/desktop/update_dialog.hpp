#pragma once

#include "quesail/auto_updater.hpp"

#include <QDialog>
#include <QPointer>
#include <QThreadPool>

class QFrame;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QTextBrowser;

namespace quesail::ui {
class Button;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * @brief Desktop dialog for checking signed release manifests, verifying SHA-256
 *        checksums off the GUI thread, and checking pre-install draft/task safety.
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

private:
    void checkRemoteUpdates();
    void importLocalManifest();
    void selectAndVerifyPackage();
    void refreshInstallPlan();

    void applyManifestBytes(const QByteArray &bytes, const QString &sourceLabel);
    void updateCheckBanner();
    void updateSafetyBadge();
    void updateVerificationBadge(bool busy = false);
    void setBadgeStyle(QLabel *badge, const QString &text, const QString &kind);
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

    // Header / Channel / Check controls
    quesail::ui::Select *channelSelect_ = nullptr;
    quesail::ui::TextInput *manifestUrlInput_ = nullptr;
    quesail::ui::Button *checkUpdatesBtn_ = nullptr;
    quesail::ui::Button *importManifestBtn_ = nullptr;
    QLabel *platformInfoLabel_ = nullptr;
    QLabel *checkStatusBadge_ = nullptr;
    QLabel *checkSummaryLabel_ = nullptr;

    // Release notes & matched artifact
    QTextBrowser *releaseNotesView_ = nullptr;
    QLabel *artifactInfoLabel_ = nullptr;

    // SHA-256 verification card
    quesail::ui::TextInput *expectedSha256Input_ = nullptr;
    quesail::ui::TextInput *expectedSignatureInput_ = nullptr;
    quesail::ui::TextInput *packagePathInput_ = nullptr;
    quesail::ui::Button *verifyPackageBtn_ = nullptr;
    QLabel *verificationBadge_ = nullptr;
    QLabel *verificationDetailLabel_ = nullptr;

    // Pre-install safety & plan card
    QLabel *safetyBadge_ = nullptr;
    QLabel *safetyDetailLabel_ = nullptr;
    quesail::ui::Button *buildPlanBtn_ = nullptr;
    QPlainTextEdit *installPlanView_ = nullptr;

    quesail::ui::PushButton *closeBtn_ = nullptr;
};
