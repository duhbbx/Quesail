#include "main_window.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_action_form.hpp"
#include "database_job.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "navigation_pane.hpp"
#include "table_pane.hpp"
#include "quesail/bulk_tables.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <algorithm>

namespace {
using namespace quesail;
using A = BulkTableAction;

QString titleFor(const CatalogNode& scope, DatabaseKind driver, bool drop) {
    if (isRedisFamily(driver)) return "清空当前库的键";
    const bool collection=isMongoFamily(driver);
    const bool single=scope.kind=="table" || scope.kind=="mongoCollection" || scope.kind=="cassandraTable";
    if (drop) return collection ? "删除所有集合" : "删除所有表";
    if (single) return collection ? "清空集合" : "清空表";
    return collection ? "清空所有集合数据" : "清空所有表数据";
}

std::optional<std::pair<BulkTablePlan, BulkTableInventory>> confirmPlan(QWidget* parent,const ConnectionProfile& p,const CatalogNode& scope,
                                                                        const BulkTableInventory& inventory,bool drop,bool preferTruncate) {
    ui::Dialog dialog(parent);
    dialog.setObjectName("bulkTableConfirmation");
    const auto title = quesail::trText(titleFor(scope, p.driver, drop));
    dialog.setWindowTitle(title);
    dialog.resize(760,620);
    auto location=scope.schema.isEmpty() ? scope.database : scope.schema;
    if (scope.kind=="table" || scope.kind=="mongoCollection" || scope.kind=="cassandraTable") location=scope.object;
    if (isRedisFamily(p.driver) && location.isEmpty()) location=p.database.isEmpty() ? "0" : p.database;
    if (location.isEmpty()) location=scope.name;
    if (location.isEmpty()) location=p.name;
    QStringList context{p.name};
    for (const auto& part:{scope.database,scope.schema,location})
        if (!part.isEmpty() && context.last()!=part) context<<part;
    const auto targetSummary=[&](int count) {
        return quesail::trText(QStringLiteral("%1 · %2 个目标")).arg(context.join(QStringLiteral(" / "))).arg(count);
    };
    auto* layout=ui::databaseActionForm::layout(dialog,title,targetSummary(inventory.tables.size()),"database");
    auto* targetLabel=dialog.findChild<QLabel*>("databaseActionTarget");

    auto* method=new ui::Select(&dialog);
    method->setObjectName("bulkTableMethod");
    if (!isCqlFamily(p.driver)) method->addItem("DELETE（默认）",int(A::DeleteRows));
    if (supportsBulkTruncate(p.driver)) method->addItem("TRUNCATE",int(A::Truncate));
    if (preferTruncate && !drop) {
        const int idx=method->findData(int(A::Truncate));
        if (idx>=0) method->setCurrentIndex(idx);
    }
    if (!drop && !isCommandDatabase(p.driver)) {
        auto* form=ui::connectionForm::section(layout,"操作方式","sliders-horizontal");
        form->addRow("清空方式",method);
    } else method->hide();

    auto* notes=new ui::MultiLineInput(&dialog);
    notes->setObjectName("bulkTableImpact");
    notes->setReadOnly(true);
    notes->setMaximumHeight(130);
    layout->addWidget(notes);

    auto* suggestionBar=new QWidget(&dialog);
    suggestionBar->setObjectName("bulkTableSuggestions");
    auto* suggestionRow=new QHBoxLayout(suggestionBar);
    suggestionRow->setContentsMargins(0,0,0,0);
    suggestionRow->setSpacing(8);
    auto* includeChildrenBtn=new QPushButton(suggestionBar);
    includeChildrenBtn->setObjectName("bulkTableIncludeChildren");
    includeChildrenBtn->setProperty("primary",true);
    auto* switchToDeleteBtn=new QPushButton(quesail::trText(QStringLiteral("改用安全 DELETE")),suggestionBar);
    switchToDeleteBtn->setObjectName("bulkTableSwitchToDelete");
    suggestionRow->addWidget(includeChildrenBtn);
    suggestionRow->addWidget(switchToDeleteBtn);
    suggestionRow->addStretch();
    layout->addWidget(suggestionBar);
    suggestionBar->setVisible(false);

    auto* preview=ui::databaseActionForm::sqlPreview(layout,p.driver,"bulkTableSqlPreview");

    auto* confirmForm=ui::connectionForm::section(layout,"操作确认","sliders-horizontal");
    auto* confirmation=new ui::TextInput(&dialog);
    confirmation->setObjectName("bulkTableConfirmName");
    confirmation->setProperty("databaseActionInput",true);
    confirmation->setPlaceholderText(location);
    confirmForm->addRow(quesail::trText(QString("输入「%1」确认")).arg(location),confirmation);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Cancel,&dialog);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto* execute=buttons->addButton(title,QDialogButtonBox::DestructiveRole);
    execute->setObjectName("executeBulkTablePlan");
    execute->setProperty("destructive",true);
    layout->addWidget(buttons);

    BulkTableInventory currentInventory=inventory;
    BulkTablePlan selected;
    const auto updateButton=[&] {
        execute->setEnabled(selected.blockers.isEmpty() && !selected.statements.isEmpty() && confirmation->text()==location);
    };
    const auto updatePlan=[&] {
        const auto action=drop ? A::Drop : A(method->currentData().toInt());
        selected=planBulkTables(p,currentInventory,action);
        if (targetLabel) targetLabel->setText(targetSummary(currentInventory.tables.size()));
        QStringList report;
        if (!selected.blockers.isEmpty()) {
            report << quesail::trText(QStringLiteral("操作已阻止"));
            for (const auto& blocker : selected.blockers)
                report << ui::translateErrorText(blocker);
        }
        if (!selected.externalCascadeWarnings.isEmpty()) {
            report << quesail::trText(QStringLiteral("级联影响提示"));
            for (const auto& warn : selected.externalCascadeWarnings)
                report << ui::translateErrorText(warn);
        }
        if (!selected.selfReferenceWarnings.isEmpty()) {
            report << quesail::trText(QStringLiteral("自引用外键提示"));
            for (const auto& warn : selected.selfReferenceWarnings)
                report << ui::translateErrorText(warn);
        }
        if (!selected.notes.isEmpty() && !report.isEmpty())
            report << quesail::trText(QStringLiteral("执行说明"));
        for (const auto& note : selected.notes)
            report << ui::translateErrorText(note);
        notes->setPlainText(report.join('\n'));
        notes->setVisible(!report.isEmpty());

        const bool showInclude=!selected.externalBlockingChildren.isEmpty() && !currentInventory.includeReferencingChildren;
        if (showInclude)
            includeChildrenBtn->setText(quesail::trText(QStringLiteral("纳入 %1 张引用子表并重算")).arg(selected.externalBlockingChildren.size()));
        includeChildrenBtn->setVisible(showInclude);

        const bool showSwitch=!drop && selected.recommendDeleteOverTruncate && method->findData(int(A::DeleteRows))>=0;
        switchToDeleteBtn->setVisible(showSwitch);
        suggestionBar->setVisible(showInclude || showSwitch);

        QStringList statements=selected.beforeTransaction;
        for (const auto& rule:selected.sessionExternalConstraints) statements<<rule.first;
        if (!selected.transaction.isEmpty())
            statements<<(selected.transaction=="JDBC_TX" ? QString("BEGIN") : selected.transaction);
        for (const auto& rule:selected.temporaryConstraints) statements<<rule.first;
        statements+=selected.statements;
        for (auto it=selected.temporaryConstraints.crbegin();it!=selected.temporaryConstraints.crend();++it)
            statements<<it->second;
        if (!selected.transaction.isEmpty()) statements<<"COMMIT";
        for (auto it=selected.sessionExternalConstraints.crbegin();it!=selected.sessionExternalConstraints.crend();++it)
            statements<<it->second;
        statements+=selected.restore;
        preview->setSourceSql(statements.isEmpty()?QString{}:statements.join(";\n")+";");
        updateButton();
    };
    QObject::connect(includeChildrenBtn,&QPushButton::clicked,&dialog,[&]{
        currentInventory=expandBulkTableInventoryWithReferencingChildren(currentInventory,p.driver);
        confirmation->clear();
        updatePlan();
    });
    QObject::connect(switchToDeleteBtn,&QPushButton::clicked,&dialog,[&]{
        const int idx=method->findData(int(A::DeleteRows));
        if (idx>=0) method->setCurrentIndex(idx);
    });
    QObject::connect(method,QOverload<int>::of(&QComboBox::currentIndexChanged),&dialog,[&]{confirmation->clear();updatePlan();});
    QObject::connect(confirmation,&QLineEdit::textChanged,&dialog,updateButton);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(execute,&QPushButton::clicked,&dialog,[&]{if (execute->isEnabled()) dialog.accept();});
    updatePlan();
    confirmation->setFocus();
    if (dialog.exec()!=QDialog::Accepted) return {};
    return std::make_pair(selected, currentInventory);
}
}

void MainWindow::bulkTableDialog(const QString& id,const quesail::CatalogNode& scope,bool drop,bool preferTruncate) {
    using namespace quesail;
    if (service_.busy() || workspaceCloseFlow_ || bulkTableBusy_) return;
    auto profile=databaseToolProfile(id,scope);
    if (!profile || profile->readOnly || !supportsBulkTables(profile->driver,scope.kind)) return;
    bulkTableBusy_=true;
    const auto title=titleFor(scope,profile->driver,drop);
    status_->setText("正在读取表及外键…");
    auto token=cancellation();
    runDatabaseJob(this,[p=*profile,scope,token]{return inspectBulkTables(p,scope,token);},
        [this,id,scope,drop,preferTruncate,title,p=*profile](std::optional<BulkTableInventory> inventory,const QString& error) {
            if (!inventory) {
                bulkTableBusy_=false;
                showError("无法核对表范围",error);
                return;
            }
            const auto finish=[&]{bulkTableBusy_=false;status_->setText(quesail::trText(QStringLiteral("未执行%1")).arg(title));};
            if (workspaceCloseFlow_ || service_.busy()) {finish();return;}
            const auto hasDraft=[&](const QVector<CatalogNode>& tables) {
                for (int i=0;i<tabs_->count();++i) {
                    for (const auto& table:tables) {
                        if (auto* page=qobject_cast<DataPane*>(tabs_->widget(i)); page && page->dirty() && page->matchesTable(id,table)) return true;
                        if (auto* page=qobject_cast<TablePane*>(tabs_->widget(i)); page && page->dirty() && page->matchesTable(id,table)) return true;
                    }
                }
                return false;
            };
            if (hasDraft(inventory->tables)) {finish();showError("有未保存的表修改","请先保存或取消目标表中的编辑。");return;}
            const auto confirmed=confirmPlan(this,p,scope,*inventory,drop,preferTruncate);
            if (!confirmed || workspaceCloseFlow_ || service_.busy() || hasDraft(confirmed->second.tables)) {finish();return;}
            const auto& selected=confirmed->first;
            const auto& targetTables=confirmed->second.tables;
            QString rejection;
            const auto job=tasks_->submit({title,quesail::trText(QString("%1 · %2 个目标")).arg(p.name).arg(selected.tables.size()),
                "bulk-tables:"+id,{}},[p,scope,plan=selected](const TaskContext& context) {
                    auto result=executeBulkTablePlan(p,scope,plan,context);
                    TaskResult task;
                    task.detail=quesail::trText(QString("已完成 %1 / %2 个目标")).arg(result.completed.size()).arg(plan.tables.size());
                    if (result.rolledBack) task.detail+="，事务已回滚";
                    if (result.uncertain) task.detail+="，请刷新核对服务器结果";
                    task.error=result.error;
                    task.cancelled=result.cancelled;
                    task.payload=QVariant::fromValue(result);
                    return task;
                },&rejection);
            if (job.isEmpty()) {finish();showError("无法启动批量操作",rejection);return;}
            auto* observer=new QObject(this);
            connect(tasks_,&BackgroundTasks::finished,observer,[this,observer,id,scope,drop,job,title,tables=targetTables]
                (const QString& done,const TaskResult& task) {
                    if (done!=job) return;
                    observer->deleteLater();
                    bulkTableBusy_=false;
                    service_.invalidateMetadata(id,scope.database);
                    navigation_->queueRefresh(id);
                    const auto result=task.payload.value<BulkTableResult>();
                    if (drop && task.error.isEmpty() && !task.cancelled) navigation_->removeTableSettings(id,tables);
                    for (int i=tabs_->count()-1;i>=0;--i) {
                        auto* tab=tabs_->widget(i);
                        const bool removed=drop && task.error.isEmpty() && !task.cancelled;
                        for (const auto& table:tables) {
                            auto* data=qobject_cast<DataPane*>(tab);
                            auto* design=qobject_cast<TablePane*>(tab);
                            const bool matchesData=data && !data->dirty() && data->matchesTable(id,table);
                            const bool matchesDesign=design && !design->dirty() && design->matchesTable(id,table);
                            if (removed && (matchesData || matchesDesign)) {tabs_->removeTab(i);tab->deleteLater();break;}
                            if (!drop && matchesData) {data->requestRefresh();break;}
                        }
                    }
                    if (!tabs_->count()) newQuery();
                    status_->setText(task.detail.isEmpty()?quesail::trText(QStringLiteral("已停止%1")).arg(title):task.detail);
                    if (!task.error.isEmpty() && (!task.cancelled || result.uncertain))
                        showError(quesail::trText(QStringLiteral("%1未完成")).arg(title),
                            task.detail+"\n"+task.error+
                            (result.completed.isEmpty()?QString{}:quesail::trText(QStringLiteral("\n已完成：%1")).arg(result.completed.join("、")))+
                            (result.constraintChanges.isEmpty()?QString{}:quesail::trText(QStringLiteral("\n已移除外键的语句：\n%1")).arg(result.constraintChanges.join('\n'))));
                    emit queryFinished();
                });
            status_->setText(quesail::trText(QStringLiteral("正在%1…")).arg(title));
        });
}
