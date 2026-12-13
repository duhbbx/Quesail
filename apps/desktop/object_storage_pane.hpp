#pragma once

#include "quesail/object_storage.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QVector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QStandardItemModel;
class QTableView;
class QToolButton;

class ObjectStoragePane final : public WorkspacePane {
    Q_OBJECT
public:
    explicit ObjectStoragePane(const QString &dataDirectory, QWidget *parent = nullptr);
    explicit ObjectStoragePane(const quesail::ConnectionProfile &profile,
                               const QString &initialBucket = {},
                               QWidget *parent = nullptr);
    ~ObjectStoragePane() override;

    QJsonObject sessionState() const override;

private:
    void loadProfiles();
    void saveProfiles();
    void applyProfileToForm(const quesail::ObjectStorageProfile &profile);
    quesail::ObjectStorageProfile currentFormProfile() const;
    void listBuckets();
    void listObjects(const QString &bucket, const QString &prefix);
    void previewSelectedObject();
    void downloadSelectedObject();
    void uploadObjectFile();
    void createFolder();
    void deleteSelectedObject();
    void abortActiveReply();
    void setBusyState(bool busy, const QString &status = {});

    QString dataDirectory_;
    QVector<quesail::ObjectStorageProfile> profiles_;
    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    QString currentBucket_;
    QString currentPrefix_;
    QVector<quesail::ObjectStorageEntry> entries_;

    QComboBox *profileCombo_ = nullptr;
    QComboBox *providerCombo_ = nullptr;
    QLineEdit *nameEdit_ = nullptr;
    QLineEdit *endpointEdit_ = nullptr;
    QLineEdit *regionEdit_ = nullptr;
    QLineEdit *accessKeyEdit_ = nullptr;
    QLineEdit *secretKeyEdit_ = nullptr;
    QCheckBox *pathStyleCheck_ = nullptr;
    QCheckBox *tlsCheck_ = nullptr;
    QToolButton *connectBtn_ = nullptr;
    QToolButton *stopBtn_ = nullptr;
    QWidget *connBox_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    bool boundMode_ = false;
    QString boundInitialBucket_;

    QListWidget *bucketList_ = nullptr;
    QLineEdit *prefixEdit_ = nullptr;
    QTableView *objectGrid_ = nullptr;
    QStandardItemModel *objectModel_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};
