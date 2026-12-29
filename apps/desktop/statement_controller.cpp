#include "main_window.hpp"
#include <QTreeWidgetItem>
#include <QLabel>
#include <QUuid>
#include <algorithm>
void MainWindow::generateStatement(QTreeWidgetItem* item,quesail::StatementTemplate kind){
    if(!item || service_.busy())return;
    const auto id=item->data(0,Qt::UserRole).toString();
    auto node=item->data(0,Qt::UserRole+2).value<quesail::CatalogNode>();
    for (auto* anc = item; anc && (node.database.isEmpty() || node.schema.isEmpty()); anc = anc->parent()) {
        const auto a = anc->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        if (node.database.isEmpty()) node.database = !a.database.isEmpty() ? a.database : (a.kind == QLatin1String("database") ? a.name : QString{});
        if (node.schema.isEmpty()) node.schema = !a.schema.isEmpty() ? a.schema : (a.kind == QLatin1String("schema") ? a.name : QString{});
    }
    const auto target=databaseToolProfile(id,node);
    if(!target)return;
    const auto profile=*target;
    if (profile.driver==quesail::DatabaseKind::IoTDb && node.kind=="view" && kind==quesail::StatementTemplate::Select) {
        try { newQuery(quesail::previewSql(profile,node),profile.id,node.database,quesail::WorkspaceTabKind::Query,node.schema); }
        catch (const std::exception& error) { showError("生成 SQL 失败",QString::fromUtf8(error.what())); }
        return;
    }
    auto request=QUuid::createUuid().toString();auto* scope=new QObject(this);
    connect(&service_,&quesail::QueryService::tableDesignCompleted,scope,[this,scope,request,profile,kind,node](const QString& response,const quesail::TableDesignResult& result){
        if(response!=request)return;scope->deleteLater();refreshWorkspaceActivity();if(result.cancelled){status_->setText("已停止生成 SQL");return;}if(!result.error.isEmpty()){showError("读取字段失败",result.error);return;}
        const QString resDb = result.definition.node.database.isEmpty() ? node.database : result.definition.node.database;
        const QString resSchema = result.definition.node.schema.isEmpty() ? node.schema : result.definition.node.schema;
        const quesail::StatementTemplateOptions tplOpts{!preferences_.minimalSqlIdentifierQuoting, preferences_.includeDatabaseInGeneratedSql};
        try{newQuery(quesail::statementTemplate(profile,result.definition,kind,tplOpts),profile.id,resDb,quesail::WorkspaceTabKind::Query,resSchema);status_->setText("已生成 SQL 草稿，尚未执行");}catch(const std::exception& e){showError("生成 SQL 失败",QString::fromUtf8(e.what()));}
    });
    if(service_.tableDefinition(profile,node,request)){refreshWorkspaceActivity();status_->setText("正在读取字段并生成 SQL…");}else scope->deleteLater();
}
