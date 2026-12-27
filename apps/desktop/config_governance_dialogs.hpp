// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/config_watch_ops.hpp"
#include "quesail/database_types.hpp"

#include <QStringList>
#include <QVector>
#include <functional>

class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

// ---------------------------------------------------------------------------
// 1. Nacos / Apollo configuration revision history & one-click rollback
// ---------------------------------------------------------------------------

class ConfigRevisionDiffDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    using RollbackCallback = std::function<void(const QString &commandJson,
                                                const quesail::ConfigRevisionEntry &rev)>;

    ConfigRevisionDiffDialog(quesail::DatabaseKind kind,
                             const QString &key,
                             const QString &group,
                             const QString &currentContent,
                             const QString &namespaceId = {},
                             RollbackCallback onRollback = {},
                             QWidget *parent = nullptr);

    void setRevisions(const QVector<quesail::ConfigRevisionEntry> &revisions);
    void setReadOnly(bool readOnly);
    void selectRevisionRow(int row);
    int revisionCount() const { return int(revisions_.size()); }
    quesail::ConfigRevisionEntry selectedRevision() const;
    QString currentDiffText() const;
    void applyTheme();

signals:
    void rollbackRequested(const QString &commandJson);

private:
    void setupUi();
    void renderDiff(int row);
    void triggerRollback();
    void updateActionState();

    quesail::DatabaseKind kind_;
    QString key_;
    QString group_;
    QString currentContent_;
    QString namespaceId_;
    RollbackCallback onRollback_;
    QVector<quesail::ConfigRevisionEntry> revisions_;
    bool readOnly_ = false;
    bool applyingTheme_ = false;
    int selectedRow_ = -1;

    QLabel *headerLabel_ = nullptr;
    QTableWidget *historyTable_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QPlainTextEdit *diffView_ = nullptr;
    QPushButton *rollbackBtn_ = nullptr;
    QPushButton *closeBtn_ = nullptr;
};

// ---------------------------------------------------------------------------
// 2. Nacos / Consul service instance health & weight governance
// ---------------------------------------------------------------------------

class ServiceGovernanceDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    static constexpr int kMaxServiceInstances = 500;
    using ApplyCallback = std::function<void(const QStringList &commands)>;

    ServiceGovernanceDialog(quesail::DatabaseKind kind,
                            const QString &group = {},
                            const QString &namespaceId = {},
                            ApplyCallback onApply = {},
                            QWidget *parent = nullptr);

    void setInstances(const QVector<quesail::ServiceInstanceEntry> &instances);
    void setReadOnly(bool readOnly);
    void applyFilter(const QString &filterText);
    int visibleRowCount() const;
    QStringList buildPendingCommands() const;
    void applyTheme();

signals:
    void applyCommandsRequested(const QStringList &commands);

private:
    void setupUi();
    void rebuildTable();
    void updatePreview();
    void applyChanges();
    void refreshHealthyBadges();

    quesail::DatabaseKind kind_;
    QString group_;
    QString namespaceId_;
    ApplyCallback onApply_;
    QVector<quesail::ServiceInstanceEntry> originalInstances_;
    QVector<quesail::ServiceInstanceEntry> editedInstances_;
    QString filterText_;
    bool readOnly_ = false;
    bool applyingTheme_ = false;

    QLineEdit *searchInput_ = nullptr;
    QTableWidget *instanceTable_ = nullptr;
    QPlainTextEdit *previewView_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPushButton *applyBtn_ = nullptr;
    QPushButton *closeBtn_ = nullptr;
};

// ---------------------------------------------------------------------------
// 3. etcd Lease / TTL countdown & Snapshot command builder
// ---------------------------------------------------------------------------

class EtcdLeaseSnapshotDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    using CommandCallback = std::function<void(const QString &commandJson)>;

    EtcdLeaseSnapshotDialog(const QString &endpoints = {},
                            CommandCallback onExecuteCommand = {},
                            QWidget *parent = nullptr);
    ~EtcdLeaseSnapshotDialog() override;

    void setLeases(const QVector<quesail::EtcdLeaseInfo> &leases);
    void setReadOnly(bool readOnly);
    void tickCountdowns();
    int leaseCount() const { return int(leases_.size()); }
    QString snapshotCommandPreview() const;
    QString lastLeaseCommandPreview() const;
    void applyTheme();

signals:
    void leaseCommandRequested(const QString &commandJson);

private:
    void setupUi();
    void rebuildLeaseRows();
    void updateCountdownCells();
    void updateSnapshotPreview();
    void executeGrant();
    void executeRevoke();
    void updateButtons();

    QString endpoints_;
    CommandCallback onExecuteCommand_;
    QVector<quesail::EtcdLeaseInfo> leases_;
    bool readOnly_ = false;
    bool applyingTheme_ = false;

    QTimer *tickTimer_ = nullptr;
    QTableWidget *leaseTable_ = nullptr;
    QSpinBox *grantTtlSpin_ = nullptr;
    QPushButton *grantBtn_ = nullptr;
    QPushButton *revokeBtn_ = nullptr;
    QLineEdit *snapshotPathInput_ = nullptr;
    QPlainTextEdit *commandPreview_ = nullptr;
    QPushButton *copySnapshotBtn_ = nullptr;
    QPushButton *closeBtn_ = nullptr;
};

// ---------------------------------------------------------------------------
// 4. ZooKeeper ephemeral / sequential flags & ACL editor
// ---------------------------------------------------------------------------

class ZkAclNodeDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    using ApplyCallback = std::function<void(const QString &commandJson)>;

    ZkAclNodeDialog(const QString &path,
                    ApplyCallback onApply = {},
                    QWidget *parent = nullptr);

    void setNodeMeta(const quesail::ZkNodeMeta &meta);
    void setReadOnly(bool readOnly);
    QVector<quesail::ConfigZkAclEntry> currentAclEntries() const;
    QString commandPreview() const;
    void applyTheme();

signals:
    void applyAclRequested(const QString &commandJson);

private:
    void setupUi();
    void refreshMetaBadges();
    void rebuildAclRows();
    void addAclRow(const quesail::ConfigZkAclEntry &entry);
    void removeSelectedAclRow();
    void updateCommandPreview();
    void applyAcl();
    void updateButtons();

    QString path_;
    ApplyCallback onApply_;
    quesail::ZkNodeMeta meta_;
    bool readOnly_ = false;
    bool applyingTheme_ = false;

    QLabel *pathLabel_ = nullptr;
    QLabel *ephemeralBadge_ = nullptr;
    QLabel *sequentialBadge_ = nullptr;
    QLabel *versionLabel_ = nullptr;
    QTableWidget *aclTable_ = nullptr;
    QPushButton *addAclBtn_ = nullptr;
    QPushButton *removeAclBtn_ = nullptr;
    QPlainTextEdit *previewView_ = nullptr;
    QPushButton *applyBtn_ = nullptr;
    QPushButton *closeBtn_ = nullptr;
};
