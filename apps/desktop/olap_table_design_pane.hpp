// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/olap_designer.hpp"
#include "workspace_pane.hpp"

#include <QString>
#include <functional>
#include <optional>

class QFrame;
class QFormLayout;
class QLabel;
class QTableView;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * @brief Dedicated per-engine OLAP table designer workspace tab entered from the
 *        left navigation tree (ClickHouse MergeTree family, Apache Doris, SelectDB, StarRocks).
 *        Each pane renders ONLY the options for its connection's database kind.
 */
class OlapTableDesignPane final : public WorkspacePane {
    Q_OBJECT

public:
    OlapTableDesignPane(const quesail::ConnectionProfile &profile,
                        const quesail::CatalogNode &node,
                        bool existing = false,
                        QWidget *parent = nullptr);
    ~OlapTableDesignPane() override;

    bool isExisting() const { return existing_; }
    bool matchesTable(const QString &id, const quesail::CatalogNode &node) const;
    quesail::DatabaseKind driver() const { return profile_.driver; }
    const quesail::CatalogNode &contextNode() const { return node_; }
    QString generatedSql() const { return cachedSql_; }
    QStringList alterStatements() const { return cachedStatements_; }
    QString tabTitle() const;
    void focusTableName();
    void setExecutionState(bool running, const QString &message = {}, bool isError = false);
    void executeCreateSql(const quesail::ConnectionProfile &authProfile,
                          const QString &sql,
                          std::function<void()> onSuccess = {});
    void executeAlterStatements(const quesail::ConnectionProfile &authProfile,
                                const QStringList &statements,
                                std::function<void()> onSuccess = {});
    void loadExistingSpec();
    void bindExecution(
        std::function<std::optional<quesail::ConnectionProfile>(const QString &)> resolveAuth,
        std::function<void()> onTableCreated,
        std::function<void(const QString &, const QString &)> onOpenQuery);
    void setBusy(bool busy) override;
    QJsonObject sessionState() const override;

signals:
    void executeSqlRequested(const QString &sql);
    void openInQueryRequested(const QString &sql);

private:
    class ColumnTableModel;

    bool isClickHouse() const;
    bool isStarRocks() const;
    QString engineLabel() const;
    void populateClickHouseEngineSelect();
    void populateDorisModelSelect();
    void updateContextualFieldStates();
    void updateActionStates();
    void applyPaneTheme();
    void addColumn();
    void removeSelectedColumn();
    void moveSelectedColumn(int delta);
    void syncKeysFromColumnModel();
    void applyClickHouseSpec(const quesail::ClickHouseTableSpec &spec);
    void applyDorisSpec(const quesail::DorisTableSpec &spec);
    void lockImmutableControls();
    quesail::ClickHouseTableSpec currentClickHouseSpec() const;
    quesail::DorisTableSpec currentDorisSpec() const;
    void refreshPreview();
    void applyValidationBadge(bool valid, int errorCount, const QStringList &errors,
                              const QStringList &warnings = {}, bool noChanges = false);

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode node_;
    QString catalogName_;
    bool existing_ = false;
    bool loaded_ = false;
    bool loading_ = false;
    QString tableName_;
    quesail::ClickHouseTableSpec beforeClickHouse_;
    quesail::DorisTableSpec beforeDoris_;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> resolveAuth_;
    std::function<void()> onTableChanged_;
    ColumnTableModel *columnModel_ = nullptr;

    QLabel *contextLabel_ = nullptr;
    QLabel *validationBadge_ = nullptr;
    QLabel *statusBanner_ = nullptr;
    quesail::ui::Button *executeBtn_ = nullptr;
    quesail::ui::Button *openQueryBtn_ = nullptr;
    quesail::ui::Button *copySqlBtn_ = nullptr;

    QFrame *basicCard_ = nullptr;
    QFrame *columnsCard_ = nullptr;
    QFrame *optionsCard_ = nullptr;
    QFrame *previewCard_ = nullptr;
    QLabel *colTitle_ = nullptr;
    QLabel *previewHeader_ = nullptr;

    // Common table metadata
    quesail::ui::TextInput *databaseEdit_ = nullptr;
    quesail::ui::TextInput *tableNameEdit_ = nullptr;
    quesail::ui::TextInput *tableCommentEdit_ = nullptr;

    // Column editor controls
    QTableView *columnsTable_ = nullptr;
    quesail::ui::Button *addColumnBtn_ = nullptr;
    quesail::ui::Button *removeColumnBtn_ = nullptr;
    quesail::ui::Button *moveUpBtn_ = nullptr;
    quesail::ui::Button *moveDownBtn_ = nullptr;

    // ClickHouse-only options (nullptr for Doris/SelectDB/StarRocks)
    quesail::ui::Select *chEngineSelect_ = nullptr;
    quesail::ui::TextInput *chOrderByEdit_ = nullptr;
    quesail::ui::TextInput *chPrimaryKeyEdit_ = nullptr;
    quesail::ui::TextInput *chPartitionByEdit_ = nullptr;
    quesail::ui::TextInput *chTtlEdit_ = nullptr;
    quesail::ui::TextInput *chVersionColEdit_ = nullptr;
    quesail::ui::TextInput *chZooPathEdit_ = nullptr;
    quesail::ui::TextInput *chReplicaNameEdit_ = nullptr;
    quesail::ui::TextInput *chSettingsEdit_ = nullptr;

    // Doris / SelectDB / StarRocks-only options (nullptr for ClickHouse)
    quesail::ui::Select *dorisModelSelect_ = nullptr;
    quesail::ui::TextInput *dorisKeyColumnsEdit_ = nullptr;
    quesail::ui::TextInput *dorisPartitionEdit_ = nullptr;
    quesail::ui::CheckBox *dorisRandomCheck_ = nullptr;
    quesail::ui::TextInput *dorisHashColumnsEdit_ = nullptr;
    quesail::ui::NumberInput *dorisBucketsSpin_ = nullptr;
    quesail::ui::NumberInput *dorisReplicationSpin_ = nullptr;
    QFormLayout *dorisOptionsForm_ = nullptr;

    // Preview & validation
    QLabel *validationDetailLabel_ = nullptr;
    QLabel *immutableHintLabel_ = nullptr;
    SqlReadOnlyView *ddlPreview_ = nullptr;
    QString cachedSql_;
    QStringList cachedStatements_;
    QString validationKind_;
    bool validationValid_ = false;
    bool statusIsError_ = false;
    bool executing_ = false;
    bool serviceBusy_ = false;
    bool syncing_ = false;
};
