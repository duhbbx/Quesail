#pragma once

#include "components.hpp"

#include <QPointer>
#include <QString>

class QDragEnterEvent;
class QDropEvent;
class QFrame;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QTabWidget;

class LicenseDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    explicit LicenseDialog(QWidget *parent = nullptr, const QString &storageDirOverride = {});
    ~LicenseDialog() override;

    void refreshStatus();

    bool exportRequestFileToPath(const QString &filePath, QString *errorOut = nullptr);
    bool loadLicenseFile(const QString &filePath);
    bool exportActiveLicenseBackupToPath(const QString &filePath, QString *errorOut = nullptr);
    bool saveDeactivationReceiptToPath(const QString &filePath,
                                       const QString &receiptCode,
                                       const QString &licenseId,
                                       QString *errorOut = nullptr);

signals:
    void licenseStatusChanged(bool active, const QString &plan);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void copyMachineRequestCode();
    void exportRequestFile();
    void revealExportedRequestFile();
    void browseLicenseFile();
    void clearSelectedLicenseFile();
    void updatePreviewForInput(const QString &tokenOrPath);
    void activateOfflineToken();
    void exportActiveLicenseBackup();
    void requestOnlineActivation();
    void deactivateCurrentLicense();

    QString storageDir_;
    QString currentLicenseId_;
    QString lastExportedRequestPath_;
    QString pendingLicenseFilePath_;

    QLabel *editionBadge_ = nullptr;
    QLabel *detailsLabel_ = nullptr;
    quesail::ui::Button *exportBackupBtn_ = nullptr;
    quesail::ui::Button *deactivateBtn_ = nullptr;

    quesail::ui::TextInput *requestCodeInput_ = nullptr;
    quesail::ui::Button *exportRequestBtn_ = nullptr;
    quesail::ui::Button *copyRequestBtn_ = nullptr;
    quesail::ui::Button *revealRequestBtn_ = nullptr;
    QLabel *exportedReqHint_ = nullptr;

    QTabWidget *modeTabs_ = nullptr;

    QFrame *dropZone_ = nullptr;
    QLabel *dropZoneLabel_ = nullptr;
    quesail::ui::Button *importFileBtn_ = nullptr;
    quesail::ui::Button *clearSelectionBtn_ = nullptr;
    QFrame *previewCard_ = nullptr;
    QLabel *previewBadge_ = nullptr;
    QLabel *previewDetailsLabel_ = nullptr;
    QPlainTextEdit *offlineTokenEdit_ = nullptr;
    quesail::ui::PushButton *activateOfflineBtn_ = nullptr;

    quesail::ui::TextInput *onlineServerInput_ = nullptr;
    quesail::ui::TextInput *onlineKeyInput_ = nullptr;
    quesail::ui::PushButton *activateOnlineBtn_ = nullptr;

    QNetworkAccessManager *netManager_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
};
