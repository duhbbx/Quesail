// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class ConfigWatchPanel;

namespace quesail {

class QueryService;
enum class KvExportFormat;

struct KvTreeEntry {
    QString fullKey;
    QString group;
    QString valuePreview;
    QString meta;
};

bool supportsKvBrowser(DatabaseKind kind);
QString kvListCommandJson(DatabaseKind kind, const QString &prefix, const QString &namespaceId = {});
QString kvGetCommandJson(DatabaseKind kind, const QString &key, const QString &group = {}, const QString &namespaceId = {});
QString kvPutCommandJson(DatabaseKind kind, const QString &key, const QString &value, const QString &group = {}, const QString &namespaceId = {});
QString kvDeleteCommandJson(DatabaseKind kind, const QString &key, const QString &group = {}, const QString &namespaceId = {});
QVector<KvTreeEntry> parseKvListResult(DatabaseKind kind, const QueryResult &result);
QStringList splitKvTreeSegments(DatabaseKind kind, const KvTreeEntry &entry);

} // namespace quesail

class KvBrowserPane final : public WorkspacePane {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    KvBrowserPane(const quesail::ConnectionProfile &profile,
                  quesail::QueryService &service,
                  ResolveProfile resolveProfile,
                  std::function<void(const QString &)> openQueryDraft,
                  std::function<void()> onCatalogMutated,
                  QWidget *parent = nullptr);
    ~KvBrowserPane() override;

    void refreshKeys();
    void populateEntries(const QVector<quesail::KvTreeEntry> &entries);
    void applyFilter(const QString &filterText);
    QVector<quesail::KvTreeEntry> visibleEntries() const;
    QString exportVisibleEntries(quesail::KvExportFormat format) const;
    void openBatchExportDialog(quesail::KvExportFormat format);
    void openConfigDiffDialog();
    void toggleWatchPanel();
    void openRevisionHistoryDialog();
    void openServiceGovernanceDialog();
    void openEtcdLeaseDialog();
    void openZkAclDialog();
    ConfigWatchPanel *watchPanel() const { return watchPanel_; }
    QJsonObject sessionState() const override;

    quesail::DatabaseKind driverKind() const { return driverKind_; }
    QString currentPrefix() const;

private:
    enum class PendingOp { None, List, Get, Put, Delete };

    void setupUi();
    void updateControls();
    void refreshThemeStyles();
    void submitCommand(PendingOp op, const QString &jsonCommand, const QString &targetKey = {}, const QString &targetGroup = {});
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void selectTreeItem(QTreeWidgetItem *item);
    void formatValueAsJson();
    void createNewKey();
    void saveCurrentValue();
    void deleteCurrentKey();
    void submitRawCommand(const QString &sessionId, const QString &jsonCommand);

    quesail::DatabaseKind driverKind_ = quesail::DatabaseKind::Unknown;
    quesail::QueryService *service_ = nullptr;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &)> openQueryDraft_;
    std::function<void()> onCatalogMutated_;
    QString sessionId_;
    QString watchSessionId_;
    QString connectionName_;
    QString namespaceId_;
    bool readOnly_ = false;
    PendingOp pendingOp_ = PendingOp::None;
    QString selectedKey_;
    QString selectedGroup_;
    QString loadedValue_;
    QHash<QString, QString> cachedValues_;
    QString activeFilter_;
    QVector<quesail::KvTreeEntry> allEntries_;

    QLabel *titleLabel_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLineEdit *prefixInput_ = nullptr;
    QToolButton *refreshBtn_ = nullptr;
    QToolButton *newKeyBtn_ = nullptr;
    QToolButton *exportBatchBtn_ = nullptr;
    QToolButton *watchToggleBtn_ = nullptr;
    QToolButton *historyBtn_ = nullptr;
    QToolButton *serviceGovBtn_ = nullptr;
    QToolButton *etcdLeaseBtn_ = nullptr;
    QToolButton *zkAclBtn_ = nullptr;
    QToolButton *openCmdBtn_ = nullptr;
    ConfigWatchPanel *watchPanel_ = nullptr;
    QLineEdit *filterInput_ = nullptr;
    QTreeWidget *keyTree_ = nullptr;
    QLabel *selectedKeyLabel_ = nullptr;
    QLabel *metaLabel_ = nullptr;
    QToolButton *formatJsonBtn_ = nullptr;
    QToolButton *compareBtn_ = nullptr;
    QToolButton *copyValueBtn_ = nullptr;
    QToolButton *saveBtn_ = nullptr;
    QToolButton *deleteBtn_ = nullptr;
    QPlainTextEdit *valueEditor_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};
