// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/object_storage.hpp"

#include <QWidget>

class QEvent;
class QNetworkAccessManager;
class QPlainTextEdit;
class QTableWidget;

namespace quesail::ui {

class ObjectStorageLifecycleTab final : public QWidget {
    Q_OBJECT

public:
    explicit ObjectStorageLifecycleTab(const quesail::ObjectStorageProfile &profile,
                                       const QString &bucket,
                                       QNetworkAccessManager *network,
                                       QWidget *parent = nullptr);

signals:
    void statusChanged(const QString &text, const QString &tone);

private:
    void loadRules();
    void saveRules();
    void clearRules();
    void addRuleRow(const quesail::S3LifecycleRule &rule);
    QVector<quesail::S3LifecycleRule> collectRules() const;

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QNetworkAccessManager *network_ = nullptr;
    QTableWidget *table_ = nullptr;
};

class ObjectStorageWebsiteCdnTab final : public QWidget {
    Q_OBJECT

public:
    explicit ObjectStorageWebsiteCdnTab(const quesail::ObjectStorageProfile &profile,
                                        const QString &bucket,
                                        QNetworkAccessManager *network,
                                        QWidget *parent = nullptr);

signals:
    void statusChanged(const QString &text, const QString &tone);

protected:
    void changeEvent(QEvent *event) override;

private:
    void loadWebsite();
    void saveWebsite();
    void deleteWebsite();
    void generatePurgeCmd();
    void applyTheme();

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QNetworkAccessManager *network_ = nullptr;
    TextInput *indexEdit_ = nullptr;
    TextInput *errorEdit_ = nullptr;
    QPlainTextEdit *cdnUrlsEdit_ = nullptr;
    QPlainTextEdit *cdnCmdEdit_ = nullptr;
    bool applyingTheme_ = false;
};

} // namespace quesail::ui
