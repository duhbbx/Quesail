// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "doris_page_host.hpp"

#include <QVector>
#include <QWidget>

class QFrame;
class QTableWidget;

namespace quesail::ui {

class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class DorisLayoutPage final : public QWidget {
public:
    explicit DorisLayoutPage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();
    void setTargetTable(const QString &dbName, const QString &tableName);
    void previewDynamicPartitionSql();
    void previewCreateIndexSql();

private:
    void buildUi();
    QFrame *buildDynamicPartitionCard();
    QFrame *buildPartitionsCard();
    QFrame *buildIndexAndAlterCard();
    QFrame *buildColocateCard();

    void refreshDynamicPartitions();
    void applyDynamicPartitionSql();
    void refreshPartitions();
    void previewAddPartitionSql();
    void executeAddPartitionSql();
    void previewDropPartitionSql();
    void executeDropPartitionSql();
    void previewTruncatePartitionSql();
    void executeTruncatePartitionSql();

    void executeCreateIndexSql();
    void previewDropIndexSql();
    void executeDropIndexSql();
    void previewBuildIndexSql();
    void executeBuildIndexSql();
    void refreshAlterJobs();
    void previewCancelAlterSql();
    void executeCancelAlterSql();

    void refreshColocateGroups();
    void previewSetColocateSql();
    void executeSetColocateSql();

    void updatePartitionModeControls();
    void updateIndexTypeControls();
    void updateHistoryControls();
    void reportError(const QString &context, const QString &detail);
    void runSqlPreview(const QString &comment,
                       const QString &statusMsg,
                       const QString &errContext,
                       const std::function<QString()> &builder);
    void runSqlExec(const QString &taskLabel,
                    const QString &okBadge,
                    const QString &errContext,
                    const std::function<QString()> &builder);
    QString buildDynamicSqlFromForm() const;
    QString buildAddPartitionSqlFromForm() const;
    QString buildCreateIndexSqlFromForm() const;
    QString currentDb() const;
    QString currentTable() const;
    QStringList parsePartitionList(const QString &raw) const;
    PushButton *makeActionButton(const QString &text,
                                 const QString &objectName,
                                 bool primary,
                                 QWidget *parent);

    DorisPageHost host_;
    QVector<QFrame *> cards_;
    QVector<PushButton *> actionButtons_;

    // Shared target
    TextInput *dbEdit_ = nullptr;
    TextInput *tableEdit_ = nullptr;

    // 1. Dynamic Partition
    QTableWidget *dynamicTable_ = nullptr;
    CheckBox *dynEnableCheck_ = nullptr;
    Select *dynTimeUnitCombo_ = nullptr;
    NumberInput *dynStartSpin_ = nullptr;
    NumberInput *dynEndSpin_ = nullptr;
    TextInput *dynPrefixEdit_ = nullptr;
    NumberInput *dynBucketsSpin_ = nullptr;
    NumberInput *dynReplSpin_ = nullptr;
    CheckBox *dynHistoryCheck_ = nullptr;
    NumberInput *dynHistoryNumSpin_ = nullptr;

    // 2. Partitions
    QTableWidget *partitionTable_ = nullptr;
    TextInput *partNameEdit_ = nullptr;
    Select *partModeCombo_ = nullptr;
    TextInput *partLowerEdit_ = nullptr;
    TextInput *partUpperEdit_ = nullptr;
    NumberInput *partBucketsSpin_ = nullptr;
    CheckBox *partForceCheck_ = nullptr;

    // 3. Index & Alter Jobs
    TextInput *indexNameEdit_ = nullptr;
    TextInput *indexColumnEdit_ = nullptr;
    Select *indexTypeCombo_ = nullptr;
    Select *indexParserCombo_ = nullptr;
    CheckBox *indexPhraseCheck_ = nullptr;
    NumberInput *indexGramSpin_ = nullptr;
    NumberInput *indexBfSizeSpin_ = nullptr;
    TextInput *indexCommentEdit_ = nullptr;
    TextInput *buildPartitionsEdit_ = nullptr;
    CheckBox *alterRollupCheck_ = nullptr;
    QTableWidget *alterTable_ = nullptr;

    // 4. Colocate Groups
    QTableWidget *colocateTable_ = nullptr;
    TextInput *colocateGroupEdit_ = nullptr;
};

} // namespace quesail::ui
