// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "workspace_pane.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QProgressBar;
class QTabWidget;
class QThread;
class QTreeWidget;

namespace quesail::ui {

class Button;
class Select;
class TextInput;

class DatabaseStoragePane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using PolicyGetter = std::function<quesail::StorageAlertPolicy()>;
    using PolicySetter = std::function<void(const quesail::StorageAlertPolicy &)>;
    using SnapshotObserver = std::function<void(const quesail::DatabaseStorageSnapshot &)>;

    DatabaseStoragePane(const QVector<quesail::ConnectionProfile> &profiles,
                        const QString &storePath,
                        ResolveProfile resolveProfile,
                        PolicyGetter getPolicy,
                        PolicySetter savePolicy,
                        SnapshotObserver onSnapshot = {},
                        const QString &initialProfileId = {},
                        const QString &initialDatabase = {},
                        const QString &initialSchema = {},
                        QWidget *parent = nullptr);
    ~DatabaseStoragePane() override;

    QJsonObject sessionState() const override;
    void focusProfile(const QString &profileId,
                      const QString &database = {},
                      const QString &schema = {});
    void refreshNow();

signals:
    void openTableRequested(const QString &profileId, const quesail::CatalogNode &table);
    void openStorageWasteRequested(const QString &profileId, const QString &database, const QString &schema);

private:
    class BreakdownBar;

    void onConnectionChanged();
    void onDatabaseChanged();
    void cancelLoad();
    void setBusy(bool busy);
    void populateDatabases(const QVector<quesail::StorageUsageItem> &dbs, const QString &selectedDb);
    void applySnapshot(const quesail::DatabaseStorageSnapshot &snapshot);
    void filterTables();
    void openAlertPolicyDialog();
    void copyMarkdownReport();
    void refreshThemeStyles();
    quesail::ConnectionProfile currentProfile(bool *ok = nullptr) const;
    QString currentProfileId() const;
    QString currentDatabase() const;

    QVector<quesail::ConnectionProfile> profiles_;
    QString storePath_;
    ResolveProfile resolveProfile_;
    PolicyGetter getPolicy_;
    PolicySetter savePolicy_;
    SnapshotObserver onSnapshot_;

    quesail::DatabaseStorageSnapshot lastSnapshot_;
    quesail::StorageAlertEvaluation lastEval_;
    quesail::Cancellation cancel_;
    QPointer<QThread> workerThread_;
    quint64 requestSeq_ = 0;
    bool busy_ = false;
    bool initializing_ = true;
    QString initialSchema_;

    Select *connectionSelect_ = nullptr;
    Select *databaseSelect_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *policyBtn_ = nullptr;
    Button *wasteBtn_ = nullptr;
    Button *copyBtn_ = nullptr;

    QFrame *alertBanner_ = nullptr;
    QLabel *alertBannerText_ = nullptr;
    QLabel *kpiTotal_ = nullptr;
    QLabel *kpiDelta_ = nullptr;
    QLabel *kpiMemory_ = nullptr;
    QLabel *kpiMemorySub_ = nullptr;
    QLabel *kpiDataIndex_ = nullptr;
    QLabel *kpiWaterSub_ = nullptr;
    QLabel *kpiTop_ = nullptr;
    BreakdownBar *breakdownBar_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTabWidget *detailTabs_ = nullptr;
    QTreeWidget *dbTree_ = nullptr;
    TextInput *tableFilter_ = nullptr;
    QTreeWidget *tableTree_ = nullptr;
    QTreeWidget *tablespaceTree_ = nullptr;
    QTreeWidget *logTree_ = nullptr;
    QTreeWidget *memoryTree_ = nullptr;
};

} // namespace quesail::ui
