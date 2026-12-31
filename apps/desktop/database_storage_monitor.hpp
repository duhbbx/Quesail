// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_storage_usage.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QMainWindow;
class QStatusBar;
class QTimer;
class QToolButton;

namespace quesail::ui {

class DatabaseStorageMonitor final : public QObject {
    Q_OBJECT

public:
    using ProfilesProvider = std::function<const QVector<quesail::ConnectionProfile> &()>;
    using PolicyProvider = std::function<quesail::StorageAlertPolicy()>;
    using OpenPaneCallback = std::function<void(const QString &profileId, const QString &database)>;
    using SnapshotObserver = std::function<void(const quesail::DatabaseStorageSnapshot &)>;

    DatabaseStorageMonitor(QMainWindow *window,
                           QStatusBar *statusBar,
                           const QString &storePath,
                           ProfilesProvider profilesProvider,
                           PolicyProvider policyProvider,
                           OpenPaneCallback openPane,
                           QObject *parent = nullptr);
    ~DatabaseStorageMonitor() override;

    void onConnectionCatalogLoaded(const QString &profileId);
    void ingestSnapshot(const quesail::DatabaseStorageSnapshot &snapshot, bool allowToast);
    void updatePolicy(const quesail::StorageAlertPolicy &policy);
    void setSnapshotObserver(SnapshotObserver observer);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct ActiveAlert {
        QString profileId;
        QString profileName;
        QString databaseScope;
        quesail::StorageAlertEvaluation evaluation;
        qint64 totalBytes = 0;
        qint64 memoryUsedBytes = -1;
        double memoryUsagePercent = -1.0;
    };

    void scheduleProbe(const QString &profileId, int delayMs);
    void runLightProbe(const QString &profileId);
    void runPeriodicSweep();
    void updateStatusPill();
    void showToast(const ActiveAlert &alert);
    void repositionToast();
    void refreshTheme();
    const quesail::ConnectionProfile *findProfile(const QString &profileId) const;

    QPointer<QMainWindow> window_;
    QString storePath_;
    ProfilesProvider profilesProvider_;
    PolicyProvider policyProvider_;
    OpenPaneCallback openPane_;
    SnapshotObserver snapshotObserver_;

    QSet<QString> openedProfiles_;
    QSet<QString> probedThisSession_;
    QSet<QString> inFlightProfiles_;
    QHash<QString, int> failureCounts_;
    QHash<QString, ActiveAlert> activeAlerts_;
    quesail::Cancellation cancel_;

    QTimer *periodicTimer_ = nullptr;
    QTimer *toastHideTimer_ = nullptr;
    QToolButton *statusPill_ = nullptr;
    QFrame *toast_ = nullptr;
    QLabel *toastTitle_ = nullptr;
    QLabel *toastBody_ = nullptr;
    QString toastProfileId_;
    QString toastDatabase_;
};

} // namespace quesail::ui
