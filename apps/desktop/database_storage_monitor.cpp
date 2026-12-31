// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_storage_monitor.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/ui_theme.hpp"

#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QPushButton>
#include <QStatusBar>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <memory>

namespace quesail::ui {

namespace {

bool silentProfileCopy(const quesail::ConnectionProfile &base, quesail::ConnectionProfile *out) {
    if (!out || !quesail::supportsDatabaseStorageUsage(base.driver))
        return false;
    quesail::ConnectionProfile copy = base;
    if (quesail::isFileDatabase(copy.driver)) {
        *out = std::move(copy);
        return true;
    }
    quesail::useSessionCredentialsOnly(copy);
    if (quesail::hasRememberedSecrets(copy) && !copy.secretsLoaded)
        quesail::loadConnectionSecrets(copy);
    const bool okCreds = !copy.password.isEmpty() ||
                         copy.credentialSource == quesail::CredentialSource::Passwordless ||
                         quesail::usesExternalDatabaseAuth(copy);
    if (!okCreds)
        return false;
    *out = std::move(copy);
    return true;
}

} // namespace

DatabaseStorageMonitor::DatabaseStorageMonitor(QMainWindow *window,
                                               QStatusBar *statusBar,
                                               const QString &storePath,
                                               ProfilesProvider profilesProvider,
                                               PolicyProvider policyProvider,
                                               OpenPaneCallback openPane,
                                               QObject *parent)
    : QObject(parent ? parent : window),
      window_(window),
      storePath_(storePath),
      profilesProvider_(std::move(profilesProvider)),
      policyProvider_(std::move(policyProvider)),
      openPane_(std::move(openPane)),
      cancel_(quesail::cancellation()) {
    if (statusBar) {
        auto *pill = new QToolButton(statusBar);
        pill->setObjectName(QStringLiteral("statusStorageAlertPill"));
        pill->setAutoRaise(true);
        pill->setCursor(Qt::PointingHandCursor);
        pill->hide();
        connect(pill, &QToolButton::clicked, this, [this] {
            if (activeAlerts_.isEmpty() || !openPane_)
                return;
            if (activeAlerts_.size() == 1) {
                const auto it = activeAlerts_.cbegin();
                openPane_(it.value().profileId, it.value().databaseScope);
                return;
            }
            QMenu menu(statusPill_);
            for (auto it = activeAlerts_.cbegin(); it != activeAlerts_.cend(); ++it) {
                const auto &a = it.value();
                const QString prefix = a.evaluation.severity == quesail::StorageAlertSeverity::Critical
                                           ? quesail::trText(QStringLiteral("[严重] "))
                                           : quesail::trText(QStringLiteral("[警告] "));
                QString label = prefix + a.profileName + QStringLiteral(" · ") + quesail::formatUsageBytes(a.totalBytes);
                if (a.memoryUsagePercent >= 0.0)
                    label += quesail::trText(QStringLiteral(" · 内存 %1%")).arg(QString::number(a.memoryUsagePercent, 'f', 1));
                menu.addAction(label,
                               this, [this, pid = a.profileId, db = a.databaseScope] {
                                   if (openPane_)
                                       openPane_(pid, db);
                               });
            }
            menu.exec(statusPill_->mapToGlobal(QPoint(0, -menu.sizeHint().height())));
        });
        statusBar->addPermanentWidget(pill);
        statusPill_ = pill;
    }

    if (window_) {
        toast_ = new QFrame(window_);
        toast_->setObjectName(QStringLiteral("storageAlertToast"));
        toast_->setFixedWidth(360);
        auto *lay = new QVBoxLayout(toast_);
        lay->setContentsMargins(12, 10, 12, 10);
        lay->setSpacing(6);

        toastTitle_ = new QLabel(toast_);
        toastTitle_->setObjectName(QStringLiteral("storageAlertToastTitle"));
        toastTitle_->setWordWrap(true);
        toastBody_ = new QLabel(toast_);
        toastBody_->setObjectName(QStringLiteral("storageAlertToastBody"));
        toastBody_->setWordWrap(true);

        auto *btns = new QHBoxLayout;
        btns->setSpacing(6);
        auto *openBtn = new QPushButton(quesail::trText(QStringLiteral("查看明细")), toast_);
        openBtn->setObjectName(QStringLiteral("storageToastOpen"));
        openBtn->setProperty("primary", true);
        auto *muteBtn = new QPushButton(quesail::trText(QStringLiteral("静默 24 小时")), toast_);
        muteBtn->setObjectName(QStringLiteral("storageToastMute"));
        auto *closeBtn = new QPushButton(quesail::trText(QStringLiteral("关闭")), toast_);
        closeBtn->setObjectName(QStringLiteral("storageToastClose"));
        btns->addWidget(openBtn);
        btns->addWidget(muteBtn);
        btns->addStretch(1);
        btns->addWidget(closeBtn);

        lay->addWidget(toastTitle_);
        lay->addWidget(toastBody_);
        lay->addLayout(btns);
        toast_->hide();

        connect(openBtn, &QPushButton::clicked, this, [this] {
            if (toastHideTimer_)
                toastHideTimer_->stop();
            toast_->hide();
            if (openPane_ && !toastProfileId_.isEmpty())
                openPane_(toastProfileId_, toastDatabase_);
        });
        connect(muteBtn, &QPushButton::clicked, this, [this] {
            if (toastHideTimer_)
                toastHideTimer_->stop();
            toast_->hide();
            if (!toastProfileId_.isEmpty()) {
                const qint64 until = QDateTime::currentMSecsSinceEpoch() + 24LL * 3600LL * 1000LL;
                quesail::muteStorageAlertForProfile(storePath_, toastProfileId_, until);
            }
        });
        connect(closeBtn, &QPushButton::clicked, this, [this] {
            if (toastHideTimer_)
                toastHideTimer_->stop();
            toast_->hide();
        });

        window_->installEventFilter(this);
        bindThemeRefresh(toast_, [this] { refreshTheme(); });
    }

    toastHideTimer_ = new QTimer(this);
    toastHideTimer_->setSingleShot(true);
    connect(toastHideTimer_, &QTimer::timeout, this, [this] {
        if (toast_)
            toast_->hide();
    });

    periodicTimer_ = new QTimer(this);
    connect(periodicTimer_, &QTimer::timeout, this, &DatabaseStorageMonitor::runPeriodicSweep);
    updatePolicy(policyProvider_ ? policyProvider_() : quesail::StorageAlertPolicy{});
    refreshTheme();
}

DatabaseStorageMonitor::~DatabaseStorageMonitor() {
    if (cancel_)
        cancel_->store(true);
}

bool DatabaseStorageMonitor::eventFilter(QObject *watched, QEvent *event) {
    if (watched == window_ && event && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        if (toast_ && toast_->isVisible())
            repositionToast();
    }
    return QObject::eventFilter(watched, event);
}

const quesail::ConnectionProfile *DatabaseStorageMonitor::findProfile(const QString &profileId) const {
    if (!profilesProvider_)
        return nullptr;
    const auto &list = profilesProvider_();
    for (int i = 0; i < int(list.size()); ++i) {
        if (list.at(i).id == profileId)
            return &list.at(i);
    }
    return nullptr;
}

void DatabaseStorageMonitor::updatePolicy(const quesail::StorageAlertPolicy &policy) {
    if (!periodicTimer_)
        return;
    if (policy.enabled && policy.periodicProbeMinutes > 0) {
        periodicTimer_->start(policy.periodicProbeMinutes * 60 * 1000);
    } else {
        periodicTimer_->stop();
    }
}

void DatabaseStorageMonitor::onConnectionCatalogLoaded(const QString &profileId) {
    if (profileId.isEmpty())
        return;
    openedProfiles_.insert(profileId);
    const auto policy = policyProvider_ ? policyProvider_() : quesail::StorageAlertPolicy{};
    if (!policy.enabled || !policy.autoProbeOnConnect)
        return;
    if (probedThisSession_.contains(profileId))
        return;
    const auto *p = findProfile(profileId);
    if (!p || !quesail::supportsDatabaseStorageUsage(p->driver))
        return;
    if (p->environment == quesail::ConnectionEnvironment::Production && !policy.probeProductionConnections)
        return;
    probedThisSession_.insert(profileId);
    scheduleProbe(profileId, 12000);
}

void DatabaseStorageMonitor::scheduleProbe(const QString &profileId, int delayMs) {
    QPointer<DatabaseStorageMonitor> self(this);
    QTimer::singleShot(delayMs, this, [self, profileId] {
        if (self)
            self->runLightProbe(profileId);
    });
}

void DatabaseStorageMonitor::runPeriodicSweep() {
    const auto policy = policyProvider_ ? policyProvider_() : quesail::StorageAlertPolicy{};
    if (!policy.enabled || policy.periodicProbeMinutes <= 0)
        return;
    int stagger = 0;
    for (const QString &pid : std::as_const(openedProfiles_)) {
        if (failureCounts_.value(pid, 0) >= 2)
            continue;
        const auto *p = findProfile(pid);
        if (!p || !quesail::supportsDatabaseStorageUsage(p->driver))
            continue;
        if (p->environment == quesail::ConnectionEnvironment::Production && !policy.probeProductionConnections)
            continue;
        scheduleProbe(pid, stagger);
        stagger += 3000;
    }
}

void DatabaseStorageMonitor::runLightProbe(const QString &profileId) {
    if (inFlightProfiles_.contains(profileId) || failureCounts_.value(profileId, 0) >= 2)
        return;
    const auto *p = findProfile(profileId);
    if (!p)
        return;
    quesail::ConnectionProfile work;
    if (!silentProfileCopy(*p, &work))
        return;
    const auto policy = policyProvider_ ? policyProvider_() : quesail::StorageAlertPolicy{};
    if (!policy.enabled)
        return;

    inFlightProfiles_.insert(profileId);
    const QString storePath = storePath_;
    const quesail::Cancellation cancel = cancel_;
    auto outcome = std::make_shared<quesail::DatabaseStorageSnapshot>();
    QPointer<DatabaseStorageMonitor> self(this);
    auto *thread = quesail::ui::createGuardedThread(
        "db_storage_probe",
        [work, storePath, cancel, outcome] {
            *outcome = quesail::collectDatabaseStorageUsage(work, {}, {}, true, cancel);
            if (outcome->error.isEmpty() && !outcome->cancelled)
                quesail::recordStorageUsageSnapshot(storePath, *outcome);
        });
    connect(thread, &QThread::finished, this, [self, profileId, outcome] {
        if (!self)
            return;
        self->inFlightProfiles_.remove(profileId);
        if (outcome->cancelled)
            return;
        if (!outcome->error.isEmpty()) {
            self->failureCounts_[profileId] = self->failureCounts_.value(profileId, 0) + 1;
            return;
        }
        self->failureCounts_.remove(profileId);
        if (self->snapshotObserver_)
            self->snapshotObserver_(*outcome);
        self->ingestSnapshot(*outcome, true);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DatabaseStorageMonitor::setSnapshotObserver(SnapshotObserver observer) {
    snapshotObserver_ = std::move(observer);
}

void DatabaseStorageMonitor::ingestSnapshot(const quesail::DatabaseStorageSnapshot &snapshot, bool allowToast) {
    if (snapshot.profileId.isEmpty() || !snapshot.error.isEmpty())
        return;
    const auto policy = policyProvider_ ? policyProvider_() : quesail::StorageAlertPolicy{};
    const auto eval = quesail::evaluateStorageAlert(snapshot, policy);
    if (eval.severity == quesail::StorageAlertSeverity::Normal) {
        activeAlerts_.remove(snapshot.profileId);
        updateStatusPill();
        return;
    }
    ActiveAlert alert;
    alert.profileId = snapshot.profileId;
    alert.profileName = snapshot.profileName;
    alert.databaseScope = snapshot.databaseScope;
    alert.evaluation = eval;
    alert.totalBytes = snapshot.totalBytes;
    alert.memoryUsedBytes = snapshot.memoryUsedBytes;
    alert.memoryUsagePercent = snapshot.memoryUsagePercent;
    activeAlerts_.insert(snapshot.profileId, alert);
    updateStatusPill();

    if (allowToast) {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (!quesail::isStorageAlertMuted(storePath_, snapshot.profileId, eval.severity,
                                          snapshot.totalBytes, policy.cooldownHours, nowMs)) {
            quesail::markStorageAlertNotified(storePath_, snapshot.profileId, eval.severity,
                                              snapshot.totalBytes, nowMs);
            showToast(alert);
        }
    }
}

void DatabaseStorageMonitor::updateStatusPill() {
    if (!statusPill_)
        return;
    if (activeAlerts_.isEmpty()) {
        statusPill_->hide();
        return;
    }
    bool anyCritical = false;
    for (auto it = activeAlerts_.cbegin(); it != activeAlerts_.cend(); ++it) {
        if (it.value().evaluation.severity == quesail::StorageAlertSeverity::Critical)
            anyCritical = true;
    }
    statusPill_->setProperty("pillSeverity", anyCritical ? QStringLiteral("critical") : QStringLiteral("warning"));
    statusPill_->setText(quesail::trText(QStringLiteral("磁盘/内存预警 (%1)")).arg(int(activeAlerts_.size())));
    statusPill_->show();
    refreshTheme();
}

void DatabaseStorageMonitor::showToast(const ActiveAlert &alert) {
    if (!toast_ || !window_)
        return;
    toastProfileId_ = alert.profileId;
    toastDatabase_ = alert.databaseScope;
    toast_->setProperty("severity",
                        alert.evaluation.severity == quesail::StorageAlertSeverity::Critical
                            ? QStringLiteral("critical")
                            : QStringLiteral("warning"));
    toastTitle_->setText(alert.evaluation.headline);
    toastBody_->setText(alert.evaluation.detail);
    refreshTheme();
    toast_->adjustSize();
    repositionToast();
    toast_->show();
    toast_->raise();
    if (toastHideTimer_) {
        if (alert.evaluation.severity == quesail::StorageAlertSeverity::Critical)
            toastHideTimer_->stop();
        else
            toastHideTimer_->start(10000);
    }
}

void DatabaseStorageMonitor::repositionToast() {
    if (!toast_ || !window_)
        return;
    const int statusH = window_->statusBar() ? window_->statusBar()->height() : 24;
    const int x = qMax(12, window_->width() - toast_->width() - 16);
    const int y = qMax(12, window_->height() - statusH - toast_->height() - 14);
    toast_->move(x, y);
}

void DatabaseStorageMonitor::refreshTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    if (statusPill_) {
        const bool crit = statusPill_->property("pillSeverity").toString() == QLatin1String("critical");
        statusPill_->setStyleSheet(QStringLiteral(
            "QToolButton#statusStorageAlertPill { background:%1; color:%2; border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }"
            "QToolButton#statusStorageAlertPill:hover { border:1px solid %2; }")
            .arg(crit ? c.badgeProdBg : c.accentSoft, crit ? c.danger : c.warning));
    }
    if (toast_) {
        const bool crit = toast_->property("severity").toString() == QLatin1String("critical");
        const QString accent = crit ? c.danger : c.warning;
        toast_->setStyleSheet(QStringLiteral(
            "QFrame#storageAlertToast { background:%1; border:1px solid %2; border-radius:4px; }"
            "QLabel#storageAlertToastTitle { color:%2; font-weight:700; }"
            "QLabel#storageAlertToastBody { color:%3; }")
            .arg(c.bgSurface, accent, c.textPrimary));
    }
}

} // namespace quesail::ui
