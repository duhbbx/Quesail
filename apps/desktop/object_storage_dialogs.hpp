// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/object_storage.hpp"

#include <QStringList>

class QEvent;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QTabWidget;
class QTreeWidget;

namespace quesail::ui {

class ObjectStoragePresignDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStoragePresignDialog(const quesail::ObjectStorageProfile &profile,
                                        const QString &bucket,
                                        const QString &objectKey,
                                        QWidget *parent = nullptr);

    QString generatedUrl() const;

protected:
    void changeEvent(QEvent *event) override;

private:
    void rebuildUrl();
    void applyTheme();

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QString objectKey_;
    Select *methodSelect_ = nullptr;
    NumberInput *expiresSpin_ = nullptr;
    QPlainTextEdit *urlEdit_ = nullptr;
    TextInput *publicUrlEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    bool applyingTheme_ = false;
};

class ObjectStorageCreateBucketDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageCreateBucketDialog(const quesail::ObjectStorageProfile &profile,
                                             QWidget *parent = nullptr);

    QString bucketName() const;

signals:
    void bucketCreated(const QString &name);

protected:
    void changeEvent(QEvent *event) override;

private:
    void validateInput();
    void submitCreate();
    void applyTheme();

    quesail::ObjectStorageProfile profile_;
    QNetworkAccessManager *network_ = nullptr;
    TextInput *nameEdit_ = nullptr;
    QLabel *nameHint_ = nullptr;
    Select *presetSelect_ = nullptr;
    TextInput *regionEdit_ = nullptr;
    Select *aclSelect_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    PushButton *createBtn_ = nullptr;
    bool busy_ = false;
    bool applyingTheme_ = false;
};

class ObjectStorageCopyMoveDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageCopyMoveDialog(const quesail::ObjectStorageProfile &profile,
                                         const QString &sourceBucket,
                                         const QString &sourceKey,
                                         const QStringList &buckets,
                                         bool defaultMove = false,
                                         QWidget *parent = nullptr);

signals:
    void operationCompleted(const QString &targetBucket, const QString &targetKey, bool moved);

protected:
    void changeEvent(QEvent *event) override;

private:
    void submitOperation();
    void applyTheme();

    quesail::ObjectStorageProfile profile_;
    QString sourceBucket_;
    QString sourceKey_;
    QNetworkAccessManager *network_ = nullptr;
    Select *modeSelect_ = nullptr;
    Select *targetBucketSelect_ = nullptr;
    TextInput *targetKeyEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    PushButton *okBtn_ = nullptr;
    bool busy_ = false;
    bool applyingTheme_ = false;
};

class ObjectStorageBucketDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageBucketDialog(const quesail::ObjectStorageProfile &profile,
                                       const QString &bucket,
                                       QWidget *parent = nullptr);

protected:
    void changeEvent(QEvent *event) override;

private:
    void configureSsl(QNetworkReply *reply);
    void setStatus(const QString &text, const QString &tone = {});
    void loadAcl();
    void applyAcl();
    void loadVersioning();
    void applyVersioning(bool enabled);
    void loadPolicy();
    void savePolicy();
    void deletePolicy();
    void loadCors();
    void saveCors();
    void deleteCors();
    void loadMultipartUploads();
    void abortSelectedMultipart();
    void abortAllMultiparts();
    void applyTheme();

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QNetworkAccessManager *network_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // ACL tab
    QLabel *aclOwnerLabel_ = nullptr;
    QTreeWidget *aclTree_ = nullptr;
    Select *aclPresetSelect_ = nullptr;

    // Versioning tab
    QLabel *versionStateLabel_ = nullptr;

    // Policy tab
    QPlainTextEdit *policyEdit_ = nullptr;

    // CORS tab
    QPlainTextEdit *corsEdit_ = nullptr;

    // Multipart tab
    QTreeWidget *multipartTree_ = nullptr;
    QVector<quesail::S3MultipartUploadInfo> multiparts_;

    bool applyingTheme_ = false;
};

} // namespace quesail::ui
