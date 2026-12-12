#pragma once

#include "components.hpp"

#include <QPointer>
#include <QString>

class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QTabWidget;

class LicenseDialog final : public quesail::ui::Dialog {
public:
    explicit LicenseDialog(QWidget *parent = nullptr, const QString &storageDirOverride = {});
    ~LicenseDialog() override;

    void refreshStatus();

private:
    void copyMachineRequestCode();
    void browseLicenseFile();
    void activateOfflineToken();
    void requestOnlineActivation();
    void deactivateCurrentLicense();

    QString storageDir_;
    QLabel *editionBadge_ = nullptr;
    QLabel *detailsLabel_ = nullptr;
    quesail::ui::TextInput *requestCodeInput_ = nullptr;
    quesail::ui::Button *copyRequestBtn_ = nullptr;
    QTabWidget *modeTabs_ = nullptr;

    QPlainTextEdit *offlineTokenEdit_ = nullptr;
    quesail::ui::Button *importFileBtn_ = nullptr;
    quesail::ui::PushButton *activateOfflineBtn_ = nullptr;
    quesail::ui::Button *deactivateBtn_ = nullptr;

    quesail::ui::TextInput *onlineServerInput_ = nullptr;
    quesail::ui::TextInput *onlineKeyInput_ = nullptr;
    quesail::ui::PushButton *activateOnlineBtn_ = nullptr;

    QNetworkAccessManager *netManager_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
};
