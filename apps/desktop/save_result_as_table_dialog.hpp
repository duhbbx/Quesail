// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/relational_quick_ops.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

class QFrame;
class QLabel;
class QTableWidget;

namespace quesail::ui {

class Select;

class SaveResultAsTableDialog : public Dialog {
    Q_OBJECT

public:
    using Executor = std::function<QString(const QString &sql, const quesail::Cancellation &cancel)>;

    SaveResultAsTableDialog(quesail::DatabaseKind kind,
                            const QString &connectionLabel,
                            const quesail::QueryResult &result,
                            const QString &sourceSelectSql,
                            const QString &defaultSchema = {},
                            const QString &defaultTableName = {},
                            QWidget *parent = nullptr);
    ~SaveResultAsTableDialog() override;

    void setExecutor(Executor executor);
    void setAllowExecuteSignal(bool allow);
    void setSchemaChoices(const QStringList &schemas);
    void bindProfileForAutoSchemas(const quesail::ConnectionProfile &profile,
                                   const QString &database = {});

    quesail::SaveResultTableOptions currentOptions() const;
    quesail::SaveResultTablePlan currentPlan() const { return currentPlan_; }
    QString previewSql() const;
    void refreshThemeStyles();

signals:
    void openSqlRequested(const QString &title, const QString &sql);
    void executeSqlRequested(const QString &sql);

private:
    void buildUi();
    void updatePlanAndPreview();
    void populateSchemaTable(const quesail::SaveResultTablePlan &plan);
    void setBusy(bool busy);
    void onCopySql();
    void onOpenInQueryTab();
    void onExecuteClicked();
    void onCancelTask();
    void updateExecuteButtonState();

    quesail::DatabaseKind kind_ = quesail::DatabaseKind::SQLite;
    QString connectionLabel_;
    quesail::QueryResult result_;
    QString sourceSelectSql_;
    quesail::SaveResultTablePlan currentPlan_;
    Executor executor_;
    bool allowExecuteSignal_ = false;
    bool busy_ = false;
    std::shared_ptr<std::atomic_bool> cancelFlag_;

    QVector<QFrame *> cards_;
    QLabel *summaryBadge_ = nullptr;
    QLabel *schemaSummaryLabel_ = nullptr;
    Select *schemaEdit_ = nullptr;
    TextInput *tableEdit_ = nullptr;
    QString boundProfileId_;
    Select *modeSelect_ = nullptr;
    NumberInput *maxRowsSpin_ = nullptr;
    CheckBox *includeDataCheck_ = nullptr;
    CheckBox *dropIfExistsCheck_ = nullptr;
    CheckBox *wrapTransactionCheck_ = nullptr;
    QTableWidget *schemaTable_ = nullptr;
    MultiLineInput *sqlPreview_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *copyBtn_ = nullptr;
    PushButton *openTabBtn_ = nullptr;
    PushButton *executeBtn_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
