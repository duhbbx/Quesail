#include <QStatusBar>
#include <QVersionNumber>
#include "catalog_node_context.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/i18n.hpp"
#include "quesail/package_design.hpp"
#include "dba_tools_launcher.hpp"
#include "doris_catalog_dialogs.hpp"
#include "navigation_partition_actions.hpp"
#include "duckdb_navigation_helpers.hpp"
#include "quesail/trigger_design.hpp"
#include "main_window_internal.hpp"
#include "data_transfer_pane.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/document_data_generation.hpp"
#include "query_snippet_controller.hpp"
#include "connection_copy_menu.hpp"
#include "connection_controller.hpp"
#include "database_job.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/consul_acl.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/pulsar_commands.hpp"
#include "quesail/neo4j.hpp"
#include "quesail/nebula_design.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "query_pane.hpp"
#include "source_pane.hpp"
#include "data_pane.hpp"
#include "redis_browser_pane.hpp"
#include "redis_flush_action.hpp"
#include "search_tree_actions.hpp"
#include "search_workbench_pane.hpp"
#include "redis_tools_dialog.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/rabbitmq_commands.hpp"
#include "quesail/artemis_commands.hpp"
#include "quesail/service_bus_commands.hpp"
#include "quesail/mqtt_commands.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QMimeData>
#include <QTabWidget>
#include <QTimer>
#include <algorithm>

namespace {
using Icon = quesail::ui::QuickActionIcon;
using quesail::ui::addIconAction;
using quesail::ui::addIconMenu;

Icon objectKindActionIcon(const QString &kind) {
  if (kind == "view" || kind == "views" || kind == "materializedView" || kind == "materializedViews" ||
      kind == "indexedView" || kind == "indexedViews" || kind == "mqt" || kind == "mqts" ||
      kind == "timescaleAggregates")
    return Icon::Views;
  if (kind == "function" || kind == "functions" || kind == "package" || kind == "packages" ||
      kind == "packageSpec")
    return Icon::Functions;
  if (kind == "procedure" || kind == "procedures" || kind == "packageBody")
    return Icon::Procedures;
  if (kind == "trigger" || kind == "triggers" || kind == "ddlTrigger" || kind == "ddlTriggers")
    return Icon::Automation;
  if (kind == "sequence" || kind == "sequences")
    return Icon::Sequence;
  if (kind == "event" || kind == "events")
    return Icon::Events;
  if (kind == "streamSource" || kind == "streamSink")
    return Icon::Network;
  if (kind == "table" || kind == "tables")
    return Icon::NewTable;
  if (kind == "column" || kind == "columns")
    return Icon::Columns;
  if (kind == "index" || kind == "indexes" || kind == "primaryKey" || kind == "uniqueKey")
    return Icon::Key;
  if (kind == "foreignKey" || kind == "foreignKeys" || kind == "synonym" || kind == "synonyms")
    return Icon::Link;
  if (kind == "check" || kind == "checks" || kind == "constraint" || kind == "constraints" || kind == "exception" || kind == "exceptions")
    return Icon::Check;
  if (kind == "type" || kind == "types" || kind == "domain" || kind == "domains")
    return Icon::Tables;
  if (kind == "schema" || kind == "schemas")
    return Icon::Folder;
  if (kind == "tablespace" || kind == "tablespaces")
    return Icon::Database;
  return Icon::Add;
}

Icon nodeActionIcon(quesail::NodeAction action, const QString &nodeKind = {}) {
  using A = quesail::NodeAction;
  switch (action) {
  case A::GenerateSql:
  case A::MongoInsertDocument: return Icon::Query;
  case A::NewConnection: return Icon::Connection;
  case A::ViewConnection: return Icon::Info; case A::CopyConnectionInfo: return Icon::ConnectionLink;
  case A::Connect: return Icon::Plug;
  case A::Disconnect: case A::DisconnectGroup: case A::DisconnectAll: return Icon::Disconnect; case A::CloseDatabase: return Icon::Close;
  case A::ImportConnections:
  case A::ImportTable: return Icon::Import;
  case A::ExportConnection:
  case A::DumpDatabaseSql:
  case A::ExportTable:
  case A::DumpTable:
  case A::ExportSnippet: return Icon::Export;
  case A::DuplicateConnection:
  case A::CopyDatabase:
  case A::CopyName:
  case A::CopyTable:
  case A::CopyTableReference: return Icon::Copy;
  case A::NewGroup:
  case A::NewSnippetGroup: return Icon::NewFolder;
  case A::RenameConnection:
  case A::RenameGroup:
  case A::RenameTable:
  case A::RenameTableGroup:
  case A::RenameObject:
  case A::RenameNamespace:
  case A::RenameSnippetGroup: case A::EditConnection: case A::EditDatabase: case A::EditTableChild:
  case A::ManageTablespace:
  case A::SetDatabaseTablespace:
  case A::MoveDb2Table:
  case A::EditCqlTableOptions:
  case A::RenameCqlKeyColumn:
  case A::EditCqlView:
  case A::EditMaterializedViewSettings:
  case A::EditSequence:
  case A::MongoEditIndex:
  case A::EditSource:
  case A::DesignGraphObject:
  case A::EditPackageSplit:
  case A::EditSnippet: return Icon::Edit;
  case A::DropNamespace:
  case A::DeleteConnection:
  case A::DeleteGroup:
  case A::DropAllTables:
  case A::DropTable:
  case A::DropSource:
  case A::DropCascade:
  case A::DropCqlColumn:
  case A::DropCqlIndex:
  case A::DeleteTableGroup:
  case A::DeleteTableChild:
  case A::MongoDropIndex:
  case A::MongoDropCollection:
  case A::FlushRedisDatabase: case A::FlushRedisAllDatabases: case A::RemoveSnippetGroup: return Icon::Remove;
  case A::MoveConnection:
  case A::ManageTableGroup: return Icon::Folder;
  case A::ToggleFavoriteTable: case A::ToggleAutoConnect: return Icon::Check;
  case A::InnoDbTablespaceTransport: case A::ManagePartitions: return Icon::Settings;
  case A::BrowseRedisKeys: return Icon::Search;
  case A::OpenDatabase:
  case A::OpenSnippet: return Icon::Open;
  case A::ServerAccounts: return Icon::Users;
  case A::ServerDashboard: return Icon::Dashboard;
  case A::OpenScheduledJobs: return Icon::Automation;
  case A::NewSqlServerIndexedView: return Icon::Views;
  case A::BuildSqlServerIndexedView: return Icon::Key;
  case A::NewDb2Mqt: return Icon::Views;
  case A::EditDb2Mqt: return Icon::Edit;
  case A::RefreshDb2Mqt: return Icon::Refresh;
  case A::DropDb2Mqt: return Icon::Remove;
  case A::NewDatabase:
  case A::NewTablespace: return Icon::Database;
  case A::NewSchema: return Icon::Folder;
  case A::NewCqlTable:
  case A::MongoCreateCollection: return Icon::NewTable;
  case A::AddCqlColumn: return Icon::Columns;
  case A::NewCqlView: return Icon::Views;
  case A::NewCqlIndex:
  case A::MongoCreateIndex: return Icon::Key;
  case A::NewSequence: return Icon::Sequence;
  case A::NewPackageBody: return Icon::Procedures;
  case A::NewTableChild:
  case A::NewSource: return objectKindActionIcon(nodeKind);
  case A::NewSourceList: return Icon::Add;
  case A::NamespaceProperties:
  case A::ObjectProperties: return Icon::Info;
  case A::ViewDependencies: return Icon::Network;
  case A::ViewDependents: return Icon::Link;
  case A::DatabaseConsole: return Icon::Terminal;
  case A::CompileObject:
  case A::BatchCompileInvalid: return Icon::Compile;
  case A::RunDatabaseSqlFile:
  case A::RefreshMaterializedView:
  case A::CallSource: return Icon::Run;
  case A::DatabaseDictionary:
  case A::Definition:
  case A::Dictionary: return Icon::Document;
  case A::SearchDatabase: return Icon::Search;
  case A::ManageSearchIndex: case A::DynamoManageTable: case A::ManageHttpDocuments: case A::DbaTools: return Icon::Settings;
  case A::OpenSearchWorkbench:
  case A::OpenMongoWorkbench:
  case A::OpenOlapTsWorkbench: return Icon::Bi;
  case A::OpenMqWorkbench: return Icon::Message;
  case A::OpenGraphWorkbench: return Icon::Network;
  case A::ManticoreManageObject: return Icon::Settings;
  case A::OpenKvBrowser: case A::EtcdKeyCommands: case A::ConsulAclCommands: case A::NacosCommands: return Icon::Key;
  case A::ZooKeeperCommands: return Icon::Network;
  case A::KafkaCommands:
  case A::PulsarCommands:
  case A::RocketMqCommands:
  case A::RabbitMqCommands:
  case A::NatsCommands:
  case A::ArtemisCommands:
  case A::SqsCommands:
  case A::ServiceBusCommands:
  case A::PubSubCommands:
  case A::MqttCommands: return Icon::Message;
  case A::SalesforceQuery: return Icon::Query;
  case A::OpenQueryLibrary: return Icon::Folder;
  case A::NewQuery:
  case A::VectorCommands:
  case A::NewSnippet: return Icon::NewQuery;
  case A::NewTable: return Icon::NewTable;
  case A::AlterTable: return Icon::EditTable;
  case A::Refresh: case A::RefreshIndexStatistics: return Icon::Refresh;
  case A::Preview: return Icon::Views;
  case A::FastOpen: return Icon::Tables;
  case A::ClearAllTables:
  case A::DeleteRows:
  case A::TruncateTable: return Icon::Erase;
  case A::MaintainTable: return Icon::Repair;
  case A::PasteTable: return Icon::Paste;
  case A::TablePermissions: return Icon::Protection;
  case A::GenerateTableData: return Icon::Automation;
  case A::TableModel: return Icon::Model;
  case A::TableBI: return Icon::Bi;
  case A::ShareTable:
  case A::ReferenceSnippet: return Icon::Link;
  case A::TableViews: return Icon::Settings;
  case A::EnableTableChild:
  case A::EnableTrigger: return Icon::Check;
  case A::DisableTableChild:
  case A::DisableTrigger: return Icon::Disable;
  case A::DebugSource: return Icon::Debug;
  case A::TriggerFunction: return Icon::Functions;
  case A::ArchiveSnippet:
  case A::ArchivedSnippets: return Icon::Backup;
  case A::Separator: break;
  }
  return Icon::Document;
}
std::optional<QJsonObject> vectorEntityForm(QWidget* parent, quesail::ConnectionProfile profile,
                                           const quesail::CatalogNode& node, QJsonObject command, const QString& title) {
  quesail::ui::Dialog dialog(parent);
  dialog.setWindowTitle(title);
  dialog.resize(540, 350);
  auto *form = new QFormLayout(&dialog);
  const bool qdrant = profile.driver == quesail::DatabaseKind::Qdrant;
  const bool weaviate = profile.driver == quesail::DatabaseKind::Weaviate;
  const bool chroma = profile.driver == quesail::DatabaseKind::ChromaDb;
  const auto database = command.value("dbName").toString(profile.database.isEmpty() ? QString("default") : profile.database);
  const auto partition = command.value("partitionName").toString();
  QString target = qdrant || weaviate ? node.object : database + '/' + node.object;
  if (chroma) {
    const auto scope = node.database.isEmpty() ? quesail::vectorProfileNamespace(profile) : node.database;
    target = scope + '/' + command.value("collectionId").toString().toLower();
  }
  if (!partition.isEmpty()) target += '/' + partition;
  auto *targetLabel = new QLabel(target, &dialog);
  targetLabel->setTextFormat(Qt::PlainText);
  targetLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  form->addRow("目标", targetLabel);
  const bool remove = command.value("operation") == "delete";
  const bool payloadOnly = command.value("operation") == "setPayload";
  QLineEdit *tenant = nullptr, *uuid = nullptr;
  if (weaviate && command.contains("tenant")) {
    tenant = new QLineEdit(command.value("tenant").toString(), &dialog);
    tenant->setReadOnly(node.kind=="vectorTenant");
    form->addRow("租户", tenant);
  }
  if (weaviate) {
    uuid = new QLineEdit(command.value("id").toString(), &dialog);
    form->addRow(command.value("operation")=="insert" ? "UUID（可选）" : "UUID", uuid);
  }
  auto *value = new QPlainTextEdit(&dialog);
  value->setObjectName("vectorEntityValue");
  if (qdrant)
    value->setPlaceholderText(remove ? QString("[1, 2]") : payloadOnly ? QString(R"({"points":[1],"payload":{"tag":"example"}})") :
        QString(R"([{"id":1,"vector":[0.1,0.2],"payload":{}}])"));
  else if (weaviate) value->setPlaceholderText(R"({"properties":{"tag":"example"}})");
  else if (chroma) value->setPlaceholderText(remove ? QString(R"({"ids":["record-1"]})") :
      command.value("operation") == "update" ? QString(R"({"ids":["record-1"],"documents":["Updated text"]})") :
      QString(R"({"ids":["record-1"],"documents":["Example text"],"embeddings":[[0.1,0.2]]})"));
  else value->setPlaceholderText(remove ? QString("id in [1, 2]") : QString("[{ ... }]"));
  if (weaviate && remove) value->hide();
  else form->addRow(chroma ? (remove ? "记录 ID 或过滤条件 JSON" : "记录批次 JSON") :
      qdrant ? (remove ? "点 ID 或过滤条件 JSON" : payloadOnly ? "属性更新 JSON" : "点 JSON") :
      remove ? "筛选条件" : "实体 JSON", value);
  QLineEdit *confirmation = nullptr;
  if (command.contains("confirm")) {
    confirmation = new QLineEdit(&dialog);
    confirmation->setObjectName("vectorEntityConfirmation");
    confirmation->setPlaceholderText(target);
    form->addRow("输入完整目标以确认", confirmation);
    if (weaviate) {
      const auto update = [targetLabel, confirmation, tenant, uuid, target] {
        QStringList parts{target};
        if (tenant && !tenant->text().isEmpty()) parts << tenant->text();
        if (uuid && !uuid->text().isEmpty()) parts << uuid->text().toLower();
        const auto scope = parts.join('/');
        targetLabel->setText(scope);
        confirmation->setPlaceholderText(scope);
      };
      if (tenant) QObject::connect(tenant,&QLineEdit::textChanged,&dialog,update);
      if (uuid) QObject::connect(uuid,&QLineEdit::textChanged,&dialog,update);
      update();
    }
  }
  auto *errorLabel = new QLabel(&dialog);
  errorLabel->setTextFormat(Qt::PlainText);
  errorLabel->setWordWrap(true);
  errorLabel->setStyleSheet("color: #a52121");
  form->addRow(errorLabel);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  buttons->button(QDialogButtonBox::Ok)->setText("执行");
  form->addRow(buttons);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
    auto input = command;
    try {
      if (qdrant) {
        const auto document = quesail::parseVectorServiceCommand(profile.driver,
            QByteArray("{\"value\":") + value->toPlainText().toUtf8() + '}').value("value");
        if (remove || payloadOnly) {
          input.remove("points");
          input.remove("filter");
        }
        if (remove) {
          if (document.isArray()) input["points"] = document;
          else if (document.isObject()) input["filter"] = document;
          else throw std::runtime_error("请输入点 ID 数组或 Qdrant 过滤条件。");
        } else if (payloadOnly) {
          if (!document.isObject()) throw std::runtime_error("请输入包含目标与 payload 的对象。");
          const auto operation = document.toObject();
          for (auto field = operation.constBegin(); field != operation.constEnd(); ++field) {
            if (!QStringList{"points","filter","payload","key"}.contains(field.key()))
              throw std::runtime_error("属性更新只接受 points、filter、payload 或 key。");
            input[field.key()] = field.value();
          }
        } else {
          input["points"] = document.isObject() ? QJsonValue(QJsonArray{document}) : document;
        }
      } else if (weaviate) {
        if (tenant) input["tenant"] = tenant->text().trimmed();
        if (uuid && (!uuid->text().trimmed().isEmpty() || input.value("operation")!="insert"))
          input["id"] = uuid->text().trimmed();
        if (!remove) {
          const auto data = quesail::parseVectorServiceCommand(profile.driver,value->toPlainText().toUtf8());
          for (auto field = data.constBegin(); field != data.constEnd(); ++field) {
            if (!QStringList{"properties","vector","vectors"}.contains(field.key()))
              throw std::runtime_error("对象内容只接受 properties、vector 或 vectors。");
            input[field.key()] = field.value();
          }
        }
      } else if (chroma) {
        const auto data = quesail::parseVectorServiceCommand(profile.driver,value->toPlainText().toUtf8());
        const QStringList allowed = remove ? QStringList{"ids","where","where_document"} :
            QStringList{"ids","documents","embeddings","metadatas","uris"};
        for (const auto& key : allowed) input.remove(key);
        for (auto field = data.constBegin(); field != data.constEnd(); ++field) {
          if (!allowed.contains(field.key())) throw std::runtime_error("记录命令中包含不支持的字段。");
          input[field.key()] = field.value();
        }
      } else if (remove) input["filter"] = value->toPlainText();
      else {
        const auto document = quesail::parseVectorServiceCommand(profile.driver,
            QByteArray("{\"value\":") + value->toPlainText().toUtf8() + '}').value("value");
        if (!document.isObject() && !document.isArray()) throw std::runtime_error("请输入一个 JSON 对象或对象数组。");
        input["data"] = document;
      }
      if (confirmation) input["confirm"] = confirmation->text();
      quesail::vectorServiceRequest(profile, input, {});
      command = std::move(input);
      dialog.accept();
    } catch (const std::exception& error) {
      errorLabel->setText(QString::fromUtf8(error.what()));
    }
  });
  return dialog.exec() == QDialog::Accepted ? std::optional(command) : std::nullopt;
}
} // namespace

void MainWindow::openMilvusRecordEditor(const QString& id,const quesail::CatalogNode& selected,bool remove,
                                         const std::function<void()>& refreshed) {
  const auto target=databaseToolProfile(id,selected);
  if (!target || target->driver!=quesail::DatabaseKind::Milvus || target->readOnly) return;
  struct Snapshot {
    quesail::CatalogNode node;
    quesail::MilvusRecordSchema schema;
    QJsonObject values;
    quesail::QueryResult snapshot;
  };
  const auto read=[remove](quesail::Database& database,quesail::CatalogNode node) {
    const auto send=[&](const QJsonObject& command,quesail::QueryLimits limits) {
      auto result=database.execute(quesail::vectorServiceCommandText(command),limits,quesail::cancellation());
      if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
      if (result.cancelled || result.truncated || result.cellTruncated)
        throw std::runtime_error("未能完整读取 Milvus 数据或目录。");
      return result;
    };
    const QJsonObject scope{{"dbName",node.database},{"collectionName",node.object}};
    auto describe=scope;
    describe["operation"]="describe";
    const auto schema=quesail::milvusRecordSchema(send(describe,{128,4*1024*1024,1024*1024}),node.object);
    if (!remove && (schema.autoId || schema.partitionKey || schema.requiredVectors.isEmpty()))
      throw std::runtime_error("结果编辑需要手动主键、明确分区和至少一个必填向量字段。");
    if (!schema.partitionKey && node.schema.isEmpty()) {
      auto list=scope;
      list["operation"]="partitions";
      const auto partitions=send(list,{10000,4*1024*1024,8192});
      if (partitions.rows.size()!=1)
        throw std::runtime_error("该集合有多个分区。请从单个分区的查询结果操作。");
      node.schema=partitions.rows.front().value(0).toString();
    }
    if (schema.partitionKey && !node.schema.isEmpty())
      throw std::runtime_error("请从自动分区键集合的集合级查询结果操作。");
    if (node.key.isEmpty()) {
      const auto selectedCells=node.tableProperties.value("resultCells").toMap();
      const auto key=selectedCells.value(schema.primaryKey);
      if (!key.isValid() || key.isNull()) throw std::runtime_error("查询结果需包含集合主键。");
      node.key=key.toString();
      node.tableProperties.remove("resultCells");
    }
    const auto result=send(quesail::milvusRecordRead(node,schema),quesail::vectorRecordReadLimits);
    if (result.rows.size()!=1 || result.rows.front().value(result.columns.indexOf(schema.primaryKey)).toString()!=node.key)
      throw std::runtime_error("未能在原分区中确认所选 Milvus 实体。");
    QJsonObject values;
    for (qsizetype column=0;column<result.columns.size();++column) {
      const auto name=result.columns.at(column);
      if (!schema.fields.contains(name)) continue;
      const auto cell=result.rows.front().at(column);
      if (result.columnTypes.value(column)=="JSON") {
        const auto document=QJsonDocument::fromJson(cell.toString().toUtf8());
        if (document.isArray()) values[name]=document.array();
        else if (document.isObject()) values[name]=document.object();
        else throw std::runtime_error("Milvus 返回了无效的 JSON 属性。");
      } else values[name]=QJsonValue::fromVariant(cell);
    }
    return Snapshot{node,schema,values,result};
  };
  status_->setText("正在读取 Milvus 实体及集合结构");
  runDatabaseJob(this,[target=*target,selected,read] {
    return read(*quesail::connectDatabase(target),selected);
  },[this,id,remove,read,refreshed](std::optional<Snapshot> loaded,const QString& error) {
    if (!loaded) { status_->setText(error.toHtmlEscaped()); return; }
    const auto profile=databaseToolProfile(id,loaded->node);
    if (!profile || profile->driver!=quesail::DatabaseKind::Milvus || profile->readOnly) return;
    const auto before=*loaded;
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(remove?"删除 Milvus 实体":"编辑 Milvus 实体");
    dialog.resize(580,440);
    auto *form=new QFormLayout(&dialog);
    QStringList scope{before.node.database,before.node.object};
    if (!before.node.schema.isEmpty()) scope << before.node.schema;
    auto *location=new QLabel(scope.join(" / "),&dialog);
    location->setTextFormat(Qt::PlainText);
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow("集合",location);
    auto *key=new QLabel(before.node.key,&dialog);
    key->setTextFormat(Qt::PlainText);
    key->setWordWrap(true);
    key->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(before.schema.primaryKey,key);
    auto *confirmation=new quesail::ui::TextInput(&dialog);
    auto *editor=new QPlainTextEdit(quesail::vectorServiceCommandText(before.values),&dialog);
    editor->setObjectName("milvusRecordValues");
    editor->setReadOnly(remove);
    if (remove) form->addRow("输入完整主键确认",confirmation);
    else confirmation->hide();
    form->addRow("实体数据",editor);
    if (!remove) {
      auto *help=new QLabel("只提交改动的字段。至少保留一个必填向量字段原样。",&dialog);
      help->setWordWrap(true);
      form->addRow(help);
    }
    auto *status=new QLabel(&dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status->setStyleSheet("color: #a52121");
    form->addRow(status);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
    auto *submit=buttons->button(QDialogButtonBox::Ok);
    submit->setText(remove?"删除实体":"保存修改");
    submit->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    form->addRow(buttons);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,[&,guard=QPointer<quesail::ui::Dialog>(&dialog)] {
      QJsonObject changes;
      QJsonObject command;
      try {
        if (remove) {
          if (confirmation->text()!=before.node.key) throw std::runtime_error("请输入完整主键。");
        } else {
          const auto value=quesail::parseVectorServiceCommand(profile->driver,editor->toPlainText().toUtf8());
          for (auto field=value.constBegin();field!=value.constEnd();++field)
            if (field.value()!=before.values.value(field.key())) changes[field.key()]=field.value();
        }
        command=quesail::milvusRecordChange(before.node,before.schema,changes,remove);
        quesail::vectorServiceRequest(*profile,command,{});
      } catch (const std::exception& failure) { status->setText(QString::fromUtf8(failure.what())); return; }
      dialog.setEnabled(false);
      runDatabaseJob(this,[profile=*profile,before,command,read,remove] {
        auto db=quesail::connectDatabase(profile);
        const auto current=read(*db,before.node);
        if (current.schema.collectionId!=before.schema.collectionId ||
            current.schema.primaryKey!=before.schema.primaryKey || current.schema.primaryType!=before.schema.primaryType ||
            current.schema.fields!=before.schema.fields || current.schema.requiredVectors!=before.schema.requiredVectors ||
            current.schema.generatedFields!=before.schema.generatedFields || current.schema.autoId!=before.schema.autoId ||
            current.schema.partitionKey!=before.schema.partitionKey ||
            current.snapshot.columns!=before.snapshot.columns || current.snapshot.rows!=before.snapshot.rows)
          throw std::runtime_error("集合或记录在编辑期间发生变化，请重新查询。");
        auto result=db->execute(quesail::vectorServiceCommandText(command),{1,65536,8192},quesail::cancellation());
        if (!remove && result.error.isEmpty() && result.affectedRows==1) {
          const auto output=result.rows.value(0).value(result.columns.indexOf("upsertIds")).toString();
          const auto ids=QJsonDocument::fromJson(output.toUtf8()).array();
          if (ids.size()!=1 || ids.at(0).toVariant().toString()!=before.node.key) {
            result.executionUnknown=true;
            result.error="Milvus 返回了不同的主键，请重新查询确认服务端状态。";
          }
        }
        return result;
      },[this,guard,status,submit,refreshed](std::optional<quesail::QueryResult> result,const QString& failure) {
        if (refreshed) refreshed();
        if (!guard) { status_->setText("请重新查询，核对 Milvus 实体当前状态。"); return; }
        if (!result || result->cancelled || result->executionUnknown || !result->error.isEmpty() || result->affectedRows!=1) {
          guard->setEnabled(true);
          submit->setEnabled(false);
          const auto detail=result?result->error:failure;
          status->setText(detail.isEmpty()?QString("Milvus 未确认记录变更，请重新查询。"):detail);
          return;
        }
        guard->accept();
        status_->setText("Milvus 实体变更已提交，请重新运行查询。");
      });
    });
    dialog.exec();
  });
}

void MainWindow::openVectorRecordEditor(const QString& id,const quesail::CatalogNode& node,
                                         const QString& operation,const std::function<void()>& refreshed) {
  using quesail::DatabaseKind;
  const bool chroma=node.kind=="chromaRecord";
  const bool qdrant=node.kind=="qdrantRecord";
  const bool remove=operation=="delete";
  const auto driver=chroma?DatabaseKind::ChromaDb:qdrant?DatabaseKind::Qdrant:DatabaseKind::Weaviate;
  const auto service=chroma?QString("ChromaDB"):qdrant?QString("Qdrant"):QString("Weaviate");
  const auto target=databaseToolProfile(id,node);
  if (!target || target->driver!=driver || target->readOnly) return;
  status_->setText(quesail::trText(QString("正在读取所选 %1 记录")).arg(service));
  const auto select=chroma?quesail::chromaRecordRead(node):
      qdrant?quesail::qdrantRecordRead(node):quesail::weaviateRecordRead(node);
  const auto read=[select,node,chroma,qdrant](quesail::Database& database) {
    const auto send=[&](const QJsonObject& command,quesail::QueryLimits limits) {
      return database.execute(quesail::vectorServiceCommandText(command),limits,quesail::cancellation());
    };
    if (qdrant) {
      const auto collections=send({{"operation","collections"}},{10000,4*1024*1024,8192});
      const auto column=collections.columns.indexOf("name");
      if (column<0 || std::none_of(collections.rows.cbegin(),collections.rows.cend(),[&](const auto& row) {
            return row.value(column).toString()==node.object;
          })) throw std::runtime_error("请使用实际集合名称查询后再编辑 Qdrant 点。");
      const auto details=send({{"operation","describe"},{"collectionName",node.object}},{128,1048576,524288});
      QJsonObject config;
      for (const auto& row:details.rows)
        if (row.value(0).toString()=="config")
          config=QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
      const auto params=config.value("params").toObject();
      const auto method=params.value("sharding_method").toString("auto");
      const bool hasShard=node.tableProperties.contains("shardKey");
      if (params.isEmpty() || (method!="auto" && method!="custom") || (method=="custom")!=hasShard)
        throw std::runtime_error("无法确定 Qdrant 点所在的分片。请使用明确的分片键查询。");
    }
    auto result=send(select,quesail::vectorRecordReadLimits);
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    if (result.cancelled || result.truncated || result.cellTruncated || result.rows.size()!=1 ||
        result.rows.front().value(result.columns.indexOf("id")).toString()!=node.key ||
        (chroma ? result.vectorReadToken.isEmpty() : result.vectorRecordScope.isEmpty()))
      throw std::runtime_error("无法在原位置完整读取所选记录。请重新查询。");
    return result;
  };
  runDatabaseJob(this,[profile=*target,read] {
    return read(*quesail::connectDatabase(profile));
  },[this,id,node,driver,service,chroma,qdrant,read,select,operation,remove,refreshed](
        std::optional<quesail::QueryResult> selected,const QString& error) {
    if (!selected) { status_->setText(error.toHtmlEscaped()); return; }
    if (qdrant && operation=="payload" &&
        selected->rows.front().value(selected->columns.indexOf("payloadHasWideIntegers")).toBool()) {
      status_->setText("此 Qdrant Payload 含超出编辑器整数精度的数值。");
      return;
    }
    const auto profile=databaseToolProfile(id,node);
    if (!profile || profile->driver!=driver || profile->readOnly) return;
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(QString(remove?"删除 %1 记录":"编辑 %1 记录").arg(service));
    dialog.resize(560,440);
    auto *form=new QFormLayout(&dialog);
    QStringList location{node.schema,node.database,node.object};
    location.removeAll(QString{});
    auto *destination=new QLabel(location.join(" / "),&dialog);
    destination->setTextFormat(Qt::PlainText);
    destination->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow("集合",destination);
    if (qdrant && node.tableProperties.contains("shardKey")) {
      const auto key=node.tableProperties.value("shardKey");
      auto *shard=new QLabel(key.toString(),&dialog);
      shard->setTextFormat(Qt::PlainText);
      shard->setTextInteractionFlags(Qt::TextSelectableByMouse);
      form->addRow("分片键",shard);
    }
    auto *recordId=new QLabel(node.key,&dialog);
    recordId->setTextFormat(Qt::PlainText);
    recordId->setWordWrap(true);
    recordId->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow("记录 ID",recordId);

    auto *editor=new QPlainTextEdit(&dialog);
    editor->setObjectName("vectorRecordChanges");
    auto *confirmation=new quesail::ui::TextInput(&dialog);
    const auto fields=chroma ? QVector<QPair<QString,QString>>{{"document","documents"},{"metadata","metadatas"},
        {"embedding","embeddings"},{"uri","uris"}} :
        qdrant ? QVector<QPair<QString,QString>>{{"payload","payload"},{"vector","vector"}} :
        QVector<QPair<QString,QString>>{{"properties","properties"},{"vector","vector"},{"vectors","vectors"}};
    QStringList editKeys;
    QJsonObject base;
    for (const auto& field:fields) {
      if (qdrant && !remove && field.first!=operation) continue;
      editKeys << field.second;
      const auto column=selected->columns.indexOf(field.first);
      const auto cell=selected->rows.front().value(column);
      if (!cell.isValid() || cell.isNull()) continue;
      if (!chroma || field.first=="metadata" || field.first=="embedding") {
        const auto parsed=QJsonDocument::fromJson(cell.toString().toUtf8());
        if (parsed.isObject()) base[field.second]=parsed.object();
        if (parsed.isArray()) base[field.second]=parsed.array();
      } else base[field.second]=cell.toString();
    }
    if (qdrant && operation=="payload" && !base.contains("payload")) base["payload"]=QJsonObject{};
    if (!chroma && !qdrant && !base.contains("properties")) base["properties"]=QJsonObject{};
    const auto suggested=quesail::vectorServiceCommandText(base);
    if (remove) {
      form->addRow("输入完整记录 ID 以确认",confirmation);
      editor->setReadOnly(true);
      editor->setPlainText(suggested);
      form->addRow("当前数据",editor);
    } else {
      confirmation->hide();
      editor->setPlainText(suggested);
      form->addRow("记录数据",editor);
      const auto guidance=chroma ? "修改需要保存的字段。省略的字段保持原值。" :
          qdrant ? (operation=="payload" ? "修改 Payload 中的字段。省略的字段保留，设为 null 会移除该字段。" :
            "修改向量的数值或具名向量。省略的具名向量保留。") :
          "可修改已有属性和向量。省略的值保留。直接编辑关联请使用 Weaviate 的引用接口。";
      auto *help=new QLabel(guidance,&dialog);
      help->setWordWrap(true);
      form->addRow(help);
    }
    if (!chroma) {
      auto *note=new QLabel("提交前会重新核对当前记录。两个客户端仍可能在同一时间提交修改。",&dialog);
      note->setWordWrap(true);
      form->addRow(note);
    }
    auto *status=new QLabel(&dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setStyleSheet("color: #a52121");
    form->addRow(status);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
    auto *submit=buttons->button(QDialogButtonBox::Ok);
    submit->setText(remove?"删除记录":"保存修改");
    submit->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    form->addRow(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&,dialogGuard=QPointer<quesail::ui::Dialog>(&dialog)] {
      QJsonObject changes;
      if (remove && confirmation->text()!=node.key) {
        status->setText("请输入完整记录 ID。");
        return;
      }
      if (!remove) {
        try {
          const auto input=editor->toPlainText().toUtf8();
          const auto value=qdrant?quesail::parseVectorServiceCommand(profile->driver,
              QByteArray(R"({"operation":"recordEdit","value":)")+input+'}').value("value").toObject():
              quesail::parseVectorServiceCommand(profile->driver,input);
          for (auto field=value.constBegin();field!=value.constEnd();++field) {
            if (!editKeys.contains(field.key()))
              throw std::runtime_error(quesail::trText(QString("可以编辑的字段为 %1。")).arg(editKeys.join("、")).toStdString());
            if (base.value(field.key())!=field.value()) changes[field.key()]=field.value();
          }
          if (qdrant) changes=quesail::qdrantRecordPatch(base,changes);
          else if (!chroma) changes=quesail::weaviateRecordPatch(base,changes);
        } catch (const std::exception& failure) { status->setText(QString::fromUtf8(failure.what())); return; }
        if (changes.isEmpty()) { status->setText("请修改至少一个字段。"); return; }
      }
      QJsonObject command;
      try {
        command=chroma?quesail::chromaRecordChange(node,selected->vectorReadToken,changes,remove):
            qdrant?quesail::qdrantRecordChange(node,operation,changes):quesail::weaviateRecordChange(node,changes,remove);
        quesail::vectorServiceRequest(*profile,command,{});
      } catch (const std::exception& failure) { status->setText(QString::fromUtf8(failure.what())); return; }
      submit->setEnabled(false);
      status->clear();
      dialog.setEnabled(false);
      runDatabaseJob(this,[target=*profile,command,chroma,qdrant,read,select,changes,remove,
          before=chroma?quesail::QueryResult{}:*selected] {
        auto db=quesail::connectDatabase(target);
        if (!chroma) {
          const auto current=read(*db);
          // Compare the full native snapshot, including creation/update time and vectors.
          if (current.columns!=before.columns || current.rows!=before.rows)
            throw std::runtime_error("记录在编辑期间发生了变化，请重新查询。");
        }
        auto result=db->execute(quesail::vectorServiceCommandText(command),{1,65536,8192},quesail::cancellation());
        if (qdrant && result.affectedRows==1 && result.error.isEmpty()) {
          // Qdrant acknowledges the operation rather than reporting the number of points touched.
          const auto after=db->execute(quesail::vectorServiceCommandText(select),quesail::vectorRecordReadLimits,
                                      quesail::cancellation());
          bool verified=!after.cancelled && after.error.isEmpty() && !after.truncated && !after.cellTruncated &&
              !after.vectorRecordScope.isEmpty() && after.rows.size()==(remove?0:1);
          if (verified && changes.contains("payload")) {
            const auto raw=after.rows.front().value(after.columns.indexOf("payload")).toString();
            const auto payload=QJsonDocument::fromJson(raw.toUtf8()).object();
            const auto expected=changes.value("payload").toObject();
            for (auto field=expected.constBegin();field!=expected.constEnd();++field)
              verified &= field.value().isNull()? !payload.contains(field.key()) : payload.value(field.key())==field.value();
          }
          if (!verified) {
            result.executionUnknown=true;
            result.error="服务端已处理请求，但重新读取时无法确认结果。请重新查询。";
          }
        }
        return result;
      },[this,dialogGuard,status,submit,refreshed,service](std::optional<quesail::QueryResult> result,const QString& failure) {
        if (!dialogGuard) {
          if (refreshed) refreshed();
          status_->setText(quesail::trText(QString("请重新查询，核对 %1 记录当前状态。")).arg(service));
          return;
        }
        if (!result || result->executionUnknown || result->cancelled || !result->error.isEmpty() || result->affectedRows!=1) {
          dialogGuard->setEnabled(true);
          if (!result || result->executionUnknown || result->cancelled) {
            if (refreshed) refreshed();
            const auto detail=result?result->error:failure;
            status->setText(detail.isEmpty()?QString("提交状态待确认，请重新查询。"):detail);
          } else {
            status->setText(result->error.isEmpty()?QString("服务端未确认更新，请重新查询。"):result->error);
            if (refreshed) refreshed();
          }
          submit->setEnabled(false);
          return;
        }
        dialogGuard->accept();
        if (refreshed) refreshed();
        status_->setText(quesail::trText(QString("%1 记录变更已提交，请重新运行查询。")).arg(service));
      });
    });
    dialog.exec();
  });
}

void MainWindow::populateNavigationMenu(QMenu *contextMenu, QTreeWidgetItem *item) {
  populateCatalogMenu(contextMenu, item, {});
}

void MainWindow::populateCatalogMenu(QMenu *contextMenu, QTreeWidgetItem *item,
                                    const std::function<void()> &refreshSearch) {
  auto &menu = *contextMenu;
  const bool group = NavigationPane::isConnectionGroup(item);
  const auto node =
      item ? item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>()
           : quesail::CatalogNode{};
  const auto kind = !item  ? QString("root")
                    : group ? QString("group")
                    : item->data(0, Qt::UserRole + 2).isValid()
                        ? node.kind
                        : QString("note");
  const auto id = item ? item->data(0, Qt::UserRole).toString() : QString{};
  auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                              [&](const auto &p) { return p.id == id; });
  const auto driver = profile == profiles_.cend()
                          ? quesail::DatabaseKind::Unknown
                          : profile->driver;
  const bool idle = !service_.busy(),
             readOnly = profile != profiles_.cend() && profile->readOnly,
             sourceWritable = !readOnly && (profile == profiles_.cend() ||
                                            !profile->http.enabled);
  const bool opened =
      kind == "connection"
          ? navigation_->connectionOpen(id)
          : navigation_->namespaceOpen(item);
  using A = quesail::NodeAction;
  auto decoratedCount = menu.actions().size();
  const auto relationKind = [](QTreeWidgetItem *it) -> QString { for (auto *p = it; p; p = p->parent()) { const auto k = p->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind; if (k == "table" || quesail::isSourceRelation(k)) return k; } return {}; };
  auto actionNode = quesail::ui::resolveCatalogNodeFromTreeItem(item); actionNode.kind = kind;
  if ((kind == "column" || kind == "columns") && !actionNode.tableProperties.contains("parentKind")) { const auto pk = relationKind(item); if (!pk.isEmpty()) actionNode.tableProperties["parentKind"] = pk; }
  if (driver==quesail::DatabaseKind::Kylin)
      appendKylinActions(menu,id,actionNode,idle && sourceWritable,refreshSearch);
  for (auto action : quesail::nodeActions(actionNode, opened, driver)) {
    QAction *added = nullptr;
    switch (action) {
    case A::NewDb2Mqt:
    case A::EditDb2Mqt:
    case A::RefreshDb2Mqt:
    case A::DropDb2Mqt: {
      using Command = quesail::Db2MqtAction;
      const auto command = action == A::NewDb2Mqt ? Command::Create : action == A::EditDb2Mqt ? Command::Edit
          : action == A::RefreshDb2Mqt ? Command::Refresh : Command::Drop;
      const auto title = command == Command::Create ? "新建物化查询表" : command == Command::Edit ? "编辑物化查询表属性"
          : command == Command::Refresh ? "刷新物化查询表" : "删除物化查询表";
      added = menu.addAction(title, this, [this, id, actionNode, command] { db2MqtDialog(id, actionNode, command); });
      added->setObjectName(command == Command::Create ? "contextNewDb2Mqt" : command == Command::Edit ? "contextEditDb2Mqt"
          : command == Command::Refresh ? "contextRefreshDb2Mqt" : "contextDropDb2Mqt");
      added->setEnabled(idle && sourceWritable);
      break;
    }
    case A::NewSqlServerIndexedView:
    case A::BuildSqlServerIndexedView: {
      const bool existing = action == A::BuildSqlServerIndexedView;
      added = menu.addAction(existing ? "建立唯一聚集索引" : "新建索引视图", this, [this, id, actionNode, existing] {
        openSqlServerIndexedViewPane(id, actionNode, existing);
      });
      added->setObjectName(existing ? "contextBuildSqlServerIndexedView" : "contextNewSqlServerIndexedView");
      added->setEnabled(idle && sourceWritable);
      break;
    }
    case A::MoveDb2Table:
      added = menu.addAction("迁移表空间", this, [this, id, actionNode] { db2TableMoveDialog(id, actionNode); });
      added->setObjectName("contextMoveDb2Table");
      added->setEnabled(idle && profile != profiles_.cend() && !profile->http.enabled);
      break;
    case A::SetDatabaseTablespace:
      if (profile != profiles_.cend() &&
          quesail::tablespaceActions(*profile, actionNode).contains(quesail::TablespaceAction::SetDatabaseDefault)) {
        added = menu.addAction("迁移数据库表空间", this, [this, id, actionNode] {
          tablespaceDialog(id, actionNode, quesail::TablespaceAction::SetDatabaseDefault);
        });
        added->setEnabled(idle);
      }
      break;
    case A::NewCqlTable:
    case A::EditCqlTableOptions:
    case A::AddCqlColumn:
    case A::DropCqlColumn:
    case A::RenameCqlKeyColumn: {
      using Operation = quesail::CqlTableAction;
      const auto operation = action == A::NewCqlTable ? Operation::Create
          : action == A::EditCqlTableOptions ? Operation::EditOptions
          : action == A::AddCqlColumn ? Operation::AddColumn
          : action == A::DropCqlColumn ? Operation::DropColumn : Operation::RenameKeyColumn;
      const QString title = operation == Operation::Create ? "新建表"
          : operation == Operation::EditOptions ? "编辑表属性"
          : operation == Operation::AddColumn ? "添加字段"
          : operation == Operation::DropColumn ? "删除字段" : "重命名主键字段";
      added = menu.addAction(title, this, [this, id, actionNode, operation] {
          cqlTableDialog(id, actionNode, operation);
      });
      added->setEnabled(idle && sourceWritable);
      break;
    }
    case A::NewCqlView:
    case A::EditCqlView: {
      const bool edit = action == A::EditCqlView;
      added = menu.addAction(edit ? "编辑物化视图属性" : "新建物化视图", this, [this, id, actionNode, edit] {
        openCqlViewPane(id, actionNode, edit);
      });
      added->setObjectName(edit ? "contextEditCqlView" : "contextNewCqlView");
      added->setEnabled(idle && sourceWritable);
      break;
    }
    case A::NewCqlIndex:
    case A::DropCqlIndex: {
      const bool drop = action == A::DropCqlIndex;
      added = menu.addAction(drop ? "删除索引" : "新建索引", this, [this, id, actionNode, drop] {
        if (drop)
          cqlIndexDialog(id, actionNode, true);
        else
          openCqlIndexPane(id, actionNode);
      });
      added->setObjectName(drop ? "contextDropCqlIndex" : "contextNewCqlIndex");
      added->setEnabled(idle && !readOnly);
      break;
    }
    case A::NewTablespace:
      if (profile != profiles_.cend() &&
          (quesail::tablespaceActions(*profile, actionNode).contains(quesail::TablespaceAction::Create) ||
           quesail::oceanBaseTablespaceDdlLimited(*profile, actionNode))) {
        const auto meta = quesail::tablespaceSurfaceMeta(profile->driver);
        if (meta.newActionLabel.isEmpty()) break;
        added = menu.addAction(meta.newActionLabel, this, [this, id, actionNode] {
          openTablespacePane(id, actionNode, quesail::TablespaceAction::Create);
        });
        added->setObjectName("contextNewTablespace");
        added->setEnabled(idle);
      }
      break;
    case A::InnoDbTablespaceTransport:
      added = menu.addAction("迁移独立表空间", this, [this, id, actionNode] { innoDbTablespaceTransportDialog(id, actionNode); });
      added->setObjectName("contextInnoDbTablespaceTransport");
      added->setEnabled(idle && sourceWritable);
      break;
    case A::ManagePartitions: if (profile != profiles_.cend()) quesail::ui::appendPartitionContextActions(menu, this, *profile, actionNode, readOnly, idle, [this, id] { auto f = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &e) { return e.id == id; }); return f == profiles_.cend() ? std::optional<quesail::ConnectionProfile>{} : std::optional<quesail::ConnectionProfile>{*f}; }, [this, id, actionNode] { handleTableStructureSaved(id, actionNode); }); break;
    case A::ManageTablespace:
      if (profile != profiles_.cend()) {
        const auto meta = quesail::tablespaceSurfaceMeta(profile->driver); const auto available = quesail::tablespaceActions(*profile, actionNode); const bool isIndex = actionNode.kind == QLatin1String("index");
        const bool hasManageable = meta.readOnlySurface || std::any_of(available.cbegin(), available.cend(), [](quesail::TablespaceAction task) { return task != quesail::TablespaceAction::Create; });
        if (!hasManageable) break;
        added = addIconAction(menu, Icon::Settings, isIndex ? quesail::trText(QStringLiteral("迁移表空间")) : meta.manageActionLabel, this, [this, id, actionNode, isIndex] { openTablespacePane(id, actionNode, isIndex ? std::optional<quesail::TablespaceAction>{quesail::TablespaceAction::MoveIndex} : std::nullopt); }); added->setObjectName(QStringLiteral("contextManageTablespace")); added->setEnabled(idle);
      }
      break;
    case A::OpenQueryLibrary:
      added = menu.addAction(actionNode.kind=="queryLibraryFile" ? "打开查询" : "打开查询库", this, [this, id, actionNode] {
          if (actionNode.kind=="queryLibraryFile") openQueryLibraryFile(id, actionNode.database, actionNode.schema, actionNode.key);
          else openQueryLibrary(id, actionNode.database, actionNode.schema, actionNode.key);
      });
      added->setObjectName("contextOpenQueryLibrary");
      break;
    case A::NewSnippet: case A::NewSnippetGroup: case A::RenameSnippetGroup:
    case A::RemoveSnippetGroup: case A::EditSnippet: case A::OpenSnippet:
    case A::ReferenceSnippet: case A::ArchiveSnippet: case A::ArchivedSnippets: case A::ExportSnippet:
      snippets_->populate(menu,action,id,actionNode);
      break;
    case A::GenerateSql: {
      auto *generate = addIconMenu(menu, Icon::Query, "生成 SQL");
      generate->setObjectName("contextGenerateSql");
      generate->setEnabled(idle);
      auto add = [&](const QString &title, quesail::StatementTemplate type) {
        using T = quesail::StatementTemplate;
        const auto icon = type == T::Select ? Icon::Search : type == T::Insert ? Icon::Add
            : type == T::Update ? Icon::Edit : Icon::Remove;
        addIconAction(*generate, icon, title, this, [this, item, type] { generateStatement(item, type); });
      };
      if (kind == "table" || kind == "iotdbDevice" || quesail::isSourceRelation(kind)) {
        add("SELECT", quesail::StatementTemplate::Select);
        if ((kind == "table" || kind == "iotdbDevice") && driver!=quesail::DatabaseKind::Kylin) {
          add("INSERT", quesail::StatementTemplate::Insert);
          if (driver!=quesail::DatabaseKind::PrestoSql) add("UPDATE", quesail::StatementTemplate::Update);
          if (driver != quesail::DatabaseKind::QuestDb) add("DELETE", quesail::StatementTemplate::Delete);
        }
      }
      appendCatalogDdlActions(*generate, id, actionNode, driver);
      break;
    }
    case A::Separator:
      menu.addSeparator();
      break;
    case A::NewConnection:
      menu.addAction("新建连接", this, &MainWindow::addConnection)
          ->setEnabled(idle);
      break;
    case A::ImportConnections:
      menu.addAction("导入连接", connectionController_, &ConnectionController::importConnections);
      break;
    case A::ExportConnection:
      menu.addAction("导出连接", connectionController_,
                     [this, id] { connectionController_->exportConnections(id); });
      break;
    case A::CopyConnectionInfo: if (profile != profiles_.cend()) quesail::ui::appendConnectionCopyMenu(menu, *profile, quesail::localStorePath(dataDirectory_), this, [this](const QString &msg) { status_->setText(msg); }, quesail::connectionCopyScopeForNode(*profile, actionNode)); break;
    case A::DuplicateConnection:
      menu.addAction("复制连接", this,
                     [this, id] { connectionController_->duplicate(id); })
          ->setEnabled(idle);
      break;
    case A::ManticoreManageObject: {
      auto* commands=addIconMenu(menu,Icon::Settings,"Manticore 操作");
      commands->setEnabled(idle);
      const auto draft=[&](Icon icon,const QString& title,const QString& sql,bool writes) {
        addIconAction(*commands,icon,title,this,[this,id,sql,actionNode] { newQuery(sql,id,actionNode.database,quesail::WorkspaceTabKind::Query,actionNode.schema); })->setEnabled(!writes || sourceWritable);
      };
      try {
        if (kind=="tables") {
          draft(Icon::Add,"新建分布式表","CREATE TABLE <table> type='distributed' local='<local_table>';",true);
          draft(Icon::Add,"新建 Percolate 表","CREATE TABLE <table> (title text, category int) type='pq';",true);
        } else if (kind=="functions" || kind=="function") {
          draft(Icon::Add,"注册 UDF","CREATE FUNCTION <function> RETURNS INT SONAME '<library.so>';",true);
          if (kind=="function") {
            const auto name=quesail::manticoreName(node.object);
            const auto library=node.tableProperties.value("library").toString();
            draft(Icon::Run,"生成调用 SQL","SELECT "+name+"(<arguments>) FROM <table> LIMIT 1;",false);
            if (!library.isEmpty()) draft(Icon::Refresh,"重新加载函数库","RELOAD PLUGINS FROM SONAME "+quesail::manticoreText(library)+";",true);
            draft(Icon::Remove,"删除 UDF","DROP FUNCTION "+name+";",true);
          }
        } else if (kind=="materializedViews" || kind=="materializedView") {
          draft(Icon::Add,"新建 Kafka 物化视图","CREATE MATERIALIZED VIEW <view> TO <destination> AS SELECT id FROM <kafka_source>;",true);
          if (kind=="materializedView") {
            const auto name=quesail::manticoreName(node.object);
            draft(Icon::Stop,"暂停摄取","ALTER MATERIALIZED VIEW "+name+" suspended=1;",true);
            draft(Icon::Run,"恢复摄取","ALTER MATERIALIZED VIEW "+name+" suspended=0;",true);
            draft(Icon::Remove,"删除物化视图","DROP MATERIALIZED VIEW "+name+";",true);
          }
        } else {
          const auto table=quesail::manticoreTableName(node);
          if (kind=="table") {
            draft(Icon::Document,"查看表状态","SHOW TABLE "+table+" STATUS;",false);
            draft(Icon::Document,"查看表设置","SHOW TABLE "+table+" SETTINGS;",false);
          }
          if (quesail::manticoreLocalRt(node)) {
            if (kind=="table")
              draft(Icon::Settings,"修改实时表设置","ALTER TABLE "+table+" <setting>='<value>';",true);
            draft(Icon::Refresh,"重建二级索引","ALTER TABLE "+table+" REBUILD SECONDARY;",true);
            if (kind!="index")
              draft(Icon::Add,"添加带索引的 JSON 属性","ALTER TABLE "+table+" ADD COLUMN <field> JSON secondary_index='1';",true);
          }
        }
      } catch (const std::exception&) {
        commands->setEnabled(false);
      }
      break;
    }
    case A::ManageHttpDocuments: {
      auto* actions=addIconMenu(menu,Icon::Document,"文档操作");
      actions->setEnabled(idle);
      const auto add=[&](Icon icon,const QString& title,const QString& operation) {
        addIconAction(*actions,icon,title,this,[this,id,node,operation] { openDocumentEditor(id,node,operation); })
            ->setEnabled(operation=="readDocument" || !readOnly);
      };
      add(Icon::Search,"按 ID 读取","readDocument");
      add(Icon::Add,"新增文档","createDocument");
      add(Icon::Edit,"编辑文档","replaceDocument");
      add(Icon::Remove,"删除文档","deleteDocument");
      break;
    }
    case A::DynamoManageTable: {
      auto* actions=addIconMenu(menu,Icon::Settings,"DynamoDB 操作");
      actions->setEnabled(idle);
      const auto add=[&](Icon icon,const QString& title,const QString& operation,bool writes) {
        addIconAction(*actions,icon,title,this,[this,id,node,operation] { openDynamoActions(id,node,operation); })
            ->setEnabled(!writes || !readOnly);
      };
      if (kind=="dynamoTables") {
        add(Icon::Add,"新建表","createTable",true);
      } else {
        add(Icon::Views,"按主键读取项目","getItem",false);
        add(Icon::Add,"新增项目","insertItem",true);
        add(Icon::Edit,"编辑项目","updateItem",true);
        add(Icon::Remove,"删除项目","deleteItem",true);
        actions->addSeparator();
        add(Icon::Protection,"设置删除保护","updateTable",true);
        add(Icon::Remove,"删除表","deleteTable",true);
      }
      break;
    }
    case A::ManageSearchIndex: {
      if (quesail::isSearchService(driver)) {
        quesail::ui::SearchTreeActionCallbacks cbs{
          [this, id] { return connectionController_->authenticatedProfile(id); },
          [this, id](const QString &draft) { newQuery(draft, id, {}); },
          [this, id] { navigation_->queueRefresh(id); for (int i = 0; i < tabs_->count(); ++i) if (auto *p = dynamic_cast<SearchWorkbenchPane *>(tabs_->widget(i)); p && p->profileId == id) p->refreshIndices(); },
          [this](const QString &msg) { statusBar()->showMessage(msg, 5000); }};
        quesail::ui::appendSearchIndexTreeActions(menu, this, driver, node, idle && !readOnly, cbs);
        break;
      }
      const bool solr=driver==quesail::DatabaseKind::Solr;
      const bool meili=driver==quesail::DatabaseKind::Meilisearch;
      const bool cloud=solr && node.detail=="solrcloud";
      const auto objectLabel = solr ? (cloud ? quesail::trText(QStringLiteral("集合"))
                                             : quesail::trText(QStringLiteral("核心")))
                                    : quesail::trText(QStringLiteral("索引"));
      auto *actions = addIconMenu(menu, Icon::Settings, quesail::trText(QStringLiteral("管理%1")).arg(objectLabel));
      actions->setEnabled(idle && !readOnly);
      const auto draft = [&](Icon icon, const QString& title, QJsonObject command, bool needsIdentity) {
        auto *entry = addIconAction(*actions, icon, title, this, [this,id,command] {
          newQuery(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)),id,{});
        });
        if (needsIdentity) entry->setEnabled(!node.key.isEmpty() && !node.object.startsWith('.'));
      };
      QJsonObject initial = solr ? (cloud ? QJsonObject{{"configSet","_default"},{"numShards",1},{"replicationFactor",1}} : QJsonObject{{"configSet",""}}) : QJsonObject{{"primaryKey","id"}};
      draft(Icon::Add,quesail::trText(QStringLiteral("新建%1")).arg(objectLabel),{{"operation","createIndex"},{"index",""},{"body",initial}},false);
      if (kind=="searchIndex") {
        auto settings = solr ? (cloud ? QJsonObject{{"readOnly",false}} : QJsonObject{{"name",""}}) : QJsonObject{};
        draft(Icon::Settings,solr && !cloud ? quesail::trText(QStringLiteral("重命名核心")) : quesail::trText(QStringLiteral("编辑%1设置")).arg(objectLabel),{{"operation","updateIndexSettings"},{"index",node.object},{"uuid",node.key},{"body",settings}},true);
        if (!solr) draft(Icon::Edit, "编辑索引 UID 或主键", {{"operation","updateIndexMapping"},{"index",node.object},{"uuid",node.key},{"body",QJsonObject{}}}, true);
        draft(Icon::Remove,quesail::trText(QStringLiteral("删除%1")).arg(objectLabel),{{"operation","deleteIndex"},{"index",node.object},{"uuid",node.key},{"confirm",""}},true);
      }
      if (meili) draft(Icon::Refresh,"查看异步任务",{{"operation","task"},{"taskUid",QJsonValue::Null}},false);
      break;
    }
    case A::NewGroup: case A::DisconnectGroup: case A::DisconnectAll:
    case A::RenameGroup:
    case A::DeleteGroup:
    case A::MoveConnection:
    case A::ManageTableGroup:
    case A::RenameTableGroup:
    case A::DeleteTableGroup:
      navigation_->appendGroupAction(menu, action, item);
      break;
    case A::ToggleFavoriteTable: {
      const bool favorite = navigation_->isFavoriteTable(id, node);
      added = menu.addAction(favorite ? QStringLiteral("取消收藏") : QStringLiteral("收藏表"),
                             this, [this, id, node] { navigation_->toggleFavoriteTable(id, node); });
      break;
    }
    case A::ServerAccounts: added = menu.addAction("用户与权限", this, [this, id, actionNode] { openServerAccounts(id,actionNode.database); }); break;
    case A::ServerDashboard: added = menu.addAction("服务器仪表盘", this, [this, id] { openServerDashboard(id); }); added->setObjectName("contextServerDashboard"); break; case A::DbaTools: if (profile != profiles_.cend()) quesail::ui::attachDbaToolsSubmenu(&menu, *profile, this); break;
    case A::OpenScheduledJobs: added = menu.addAction("计划任务", this, [this, id, actionNode] { openScheduledJobs(id, actionNode, true); }); added->setObjectName("contextScheduledJobs"); break;
    case A::Connect: menu.addAction(connectAction_); break;
    case A::ViewConnection:
      added = menu.addAction("查看连接", this, [this, id] { connectionController_->view(id); });
      break;
    case A::EditConnection:
      menu.addAction(editConnectionAction_);
      break;
    case A::ToggleAutoConnect:
      if (profile != profiles_.cend()) { const bool next = !profile->advanced.autoConnect; const QString name = profile->name; added = menu.addAction(next ? QStringLiteral("启用启动时自动连接") : QStringLiteral("取消启动时自动连接"), this, [this, id, name, next] { auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) { return p.id == id; }); if (it == profiles_.end()) return; it->advanced.autoConnect = next; saveProfileMetadataAsync(store_, id, [next](quesail::ConnectionProfile &entry) { if (entry.advanced.autoConnect == next) return false; entry.advanced.autoConnect = next; return true; }, this, [this](const QString &err) { if (!err.isEmpty()) showError(quesail::trText(QStringLiteral("无法保存连接配置")), err); else lastConnectionsDigest_ = quesail::desktop::main_window_detail::connectionsDigest(dataDirectory_); }); status_->setText(quesail::trText(next ? QStringLiteral("已启用“%1”的启动时自动连接") : QStringLiteral("已取消“%1”的启动时自动连接")).arg(name)); }); added->setObjectName("contextToggleAutoConnect"); }
      break;
    case A::Disconnect: {
      const QPersistentModelIndex index(navigation_->indexFor(item));
      auto *close =
          menu.addAction(disconnectAction_->text(), this, [this, index] {
            QTimer::singleShot(0, this, [this, index] {
              if (index.isValid())
                closeConnection(navigation_->itemFor(index));
            });
          });
      close->setEnabled(disconnectAction_->isEnabled());
      break;
    }
    case A::RenameConnection:
      menu.addAction(renameAction_);
      break;
    case A::DeleteConnection:
      menu.addAction(removeAction_);
      break;
    case A::BrowseRedisKeys: added = menu.addAction("浏览 Redis 键", this, [this, id, actionNode] { openRedisBrowser(id, actionNode.database); }); break;
    case A::FlushRedisDatabase: case A::FlushRedisAllDatabases: { const bool flushAll = action == A::FlushRedisAllDatabases; quesail::ui::addRedisFlushContextAction(menu, this, flushAll, id, actionNode, idle && !readOnly, [this, id] { return connectionController_->authenticatedProfile(id); }, [this, id, flushAll](const QString &dbIdx) { navigation_->queueRefresh(id); for (int i = 0; i < tabs_->count(); ++i) if (auto *p = dynamic_cast<RedisBrowserPane *>(tabs_->widget(i)); p && p->profileId == id && (flushAll || p->database == dbIdx)) p->startScan(); }, [this](const QString &msg) { statusBar()->showMessage(msg, 5000); }); break; }
    case A::OpenSearchWorkbench: {
      QString section = QStringLiteral("overview");
      QString indexName;
      if (kind == "searchIndexes") section = QStringLiteral("indices");
      else if (kind == "searchIndex") { section = QStringLiteral("documents"); indexName = node.object; }
      else if (kind == "searchAliases" || kind == "searchAlias") section = QStringLiteral("aliases");
      else if (kind == "searchTemplates" || kind == "searchTemplate") section = QStringLiteral("templates");
      added = menu.addAction("打开搜索工作台", this, [this, id, section, indexName] {
        openSearchWorkbench(id, section, indexName);
      });
      break;
    }
    case A::OpenMongoWorkbench: {
      QString section = QStringLiteral("collections");
      QString collectionName;
      if (kind == "mongoCollection") {
        section = QStringLiteral("documents");
        collectionName = node.object;
      } else if (kind == "index") {
        section = QStringLiteral("indexes");
        collectionName = node.object;
      }
      added = menu.addAction("打开 MongoDB 工作台", this, [this, id, section, db = actionNode.database, collectionName] {
        openMongoWorkbench(id, section, db, collectionName);
      });
      added->setObjectName(QStringLiteral("contextOpenMongoWorkbench"));
      break;
    }
    case A::OpenMqWorkbench: {
      QString section = QStringLiteral("overview");
      QString target;
      if (kind == "kafkaTopic" || kind == "kafkaPartition" || kind == "rabbitQueue" ||
          kind == "rabbitExchange" || kind == "rocketTopic" || kind == "rocketQueue" || kind == "natsStream") {
        section = QStringLiteral("messages");
        target = node.object.isEmpty() ? node.name : node.object;
      } else if (kind == "kafkaGroups" || kind == "kafkaGroup" || kind == "rabbitConsumers" ||
                 kind == "rocketGroups" || kind == "rocketGroup" || kind == "natsConsumer") {
        section = QStringLiteral("groups");
      }
      added = menu.addAction("打开消息队列工作台", this, [this, id, section, target] {
        openMqWorkbench(id, section, target);
      });
      added->setObjectName(QStringLiteral("contextOpenMqWorkbench"));
      break;
    }
    case A::OpenGraphWorkbench: {
      const QString db = (kind == "database" || kind == "nebulaSpace") ? (actionNode.database.isEmpty() ? actionNode.name : actionNode.database) : actionNode.database;
      QString initialQuery;
      if (driver == quesail::DatabaseKind::Neo4j && kind == "neoLabel" && !node.object.isEmpty()) {
        QString label = node.object;
        label.replace(QLatin1Char('`'), QStringLiteral("``"));
        initialQuery = QStringLiteral("MATCH (n:`%1`) RETURN n LIMIT 50").arg(label);
      } else if (driver == quesail::DatabaseKind::NebulaGraph && (kind == "nebulaTag" || kind == "nebulaEdge") && !node.object.isEmpty()) {
        QString tag = node.object;
        tag.replace(QLatin1Char('`'), QStringLiteral("``"));
        initialQuery = QStringLiteral("MATCH (v:`%1`)-[e]-(m) RETURN v, e, m LIMIT 50").arg(tag);
      }
      added = menu.addAction("打开图谱工作台", this, [this, id, db, initialQuery] {
        openGraphWorkbench(id, db, initialQuery);
      });
      added->setObjectName(QStringLiteral("contextOpenGraphWorkbench"));
      break;
    }
    case A::OpenOlapTsWorkbench: {
      const bool tsMode = quesail::olapTsWorkbenchMode(driver) == quesail::OlapTsWorkbenchMode::TimeSeries;
      QString section = tsMode ? QStringLiteral("catalog") : QStringLiteral("partitions");
      QString tableName;
      if (kind == "table" || kind == "iotdbDevice" || kind == "cnosStream" || kind == "materializedView") {
        section = tsMode ? QStringLiteral("timeseries") : QStringLiteral("partitions");
        tableName = node.object.isEmpty() ? node.name : node.object;
      } else if (kind == "database" && tsMode) {
        section = QStringLiteral("storage");
      }
      const QString label = tsMode ? QStringLiteral("打开时序工作台") : QStringLiteral("打开 OLAP 工作台");
      added = menu.addAction(label, this, [this, id, section, db = actionNode.database, tableName] {
        openOlapTsWorkbench(id, section, db, tableName);
      });
      added->setObjectName(QStringLiteral("contextOpenOlapTsWorkbench"));
      break;
    }
    case A::OpenKvBrowser:
      added = menu.addAction("打开 KV 浏览器", this, [this, id] { openKvBrowser(id); });
      added->setObjectName(QStringLiteral("contextOpenKvBrowser")); break;
    case A::OpenDatabase:
    case A::CloseDatabase: {
      if (action == A::OpenDatabase && kind == "externalCatalog" && quesail::hasOlapWorkbench(driver)) {
        const auto *profPtr = profile != profiles_.cend() ? &(*profile) : nullptr;
        added = menu.addAction(olapCatalogActionLabel(action, node, profPtr), this, [this, item, action] { handleOlapCatalogAction(item, action); });
        added->setObjectName("contextSetDefaultCatalog");
        added->setEnabled(idle);
        added = nullptr;
        break;
      }
      const bool close = action == A::CloseDatabase;
      auto *treeItem = refreshSearch ? navigation_->catalogItem(id, node) : item;
      const QPersistentModelIndex target(navigation_->indexFor(treeItem));
      const auto label = close ? (kind == "schema" ? "关闭 Schema" : "关闭数据库") : (kind == "schema" ? "打开 Schema" : "打开数据库");
      added = menu.addAction(label, this, [this, target, close] {
        if (auto *current = navigation_->itemFor(target)) { if (close) closeDatabase(current); else navigation_->openDatabase(current); }
      });
      if (refreshSearch && !target.isValid()) { added->setToolTip("请先在左侧导航载入这个节点"); added->setEnabled(false); added = nullptr; }
      break;
    }
    case A::NewDatabase:
      if (kind == "externalCatalog" && quesail::hasOlapWorkbench(driver)) {
        added = menu.addAction(olapCatalogActionLabel(action, node, nullptr), this, [this, item, action] { handleOlapCatalogAction(item, action); });
      } else {
        added = menu.addAction("新建数据库", this, [this, item] { namespaceDialog(item, quesail::NamespaceKind::Database); });
      }
      added->setObjectName("contextNewDatabase"); added->setEnabled(!readOnly && idle); added = nullptr; break;
    case A::NewSchema:
      added = menu.addAction(
          driver == quesail::DatabaseKind::Oracle ? "新建用户 / Schema"
          : quesail::isCqlFamily(driver) ? "新建键空间" : driver==quesail::DatabaseKind::BigQuery ? "新建数据集" : "新建 Schema",
          this, [this, item] { namespaceDialog(item, quesail::NamespaceKind::Schema); });
      added->setObjectName("contextNewSchema"); added->setEnabled(!readOnly && idle); added = nullptr; break;
    case A::DropNamespace:
      if ((kind == "externalCatalog" || kind == "externalCatalogDb") && quesail::hasOlapWorkbench(driver)) {
        added = menu.addAction(olapCatalogActionLabel(action, node, nullptr), this, [this, item, action] { handleOlapCatalogAction(item, action); });
        added->setObjectName("contextDropNamespace"); added->setEnabled(!readOnly && idle && !namespaceDeletion_); added = nullptr; break;
      }
      added = menu.addAction(quesail::isCqlFamily(driver) ? "删除键空间"
                             : driver==quesail::DatabaseKind::BigQuery ? "删除数据集"
                             : kind == "database" ? "删除数据库"
                             : driver == quesail::DatabaseKind::Oracle
                                 ? "删除用户 / Schema"
                                 : "删除 Schema",
                             this, [this, item] { dropNamespaceDialog(item); });
      added->setObjectName("contextDropNamespace"); added->setEnabled(!readOnly && idle && !namespaceDeletion_); added = nullptr; break;
    case A::EditDatabase:
    case A::DatabaseConsole:
    case A::RunDatabaseSqlFile:
    case A::DatabaseDictionary:
    case A::SearchDatabase: {
      using Handler = void (MainWindow::*)(const QString &, const quesail::CatalogNode &);
      Handler handler;
      QString title, objectName;
      switch (action) {
      case A::EditDatabase:
        handler = &MainWindow::editDatabaseProperties;
        title = quesail::isCqlFamily(driver) ? "编辑键空间" : "编辑数据库";
        objectName = "contextEditDatabase";
        break;
      case A::DatabaseConsole:
        handler = &MainWindow::openDatabaseConsole;
        title = "命令列"; objectName = "contextDatabaseConsole";
        break;
      case A::RunDatabaseSqlFile:
        handler = &MainWindow::runDatabaseSqlFile;
        title = "执行 SQL 文件"; objectName = "contextRunDatabaseSqlFile";
        break;
      case A::DatabaseDictionary:
        handler = &MainWindow::showDatabaseDictionary;
        title = "数据库字典"; objectName = "contextDatabaseDictionary";
        break;
      default:
        handler = &MainWindow::openDatabaseSearch;
        title = kind == "connection" ? "在连接中查找" :
                kind == "schema" ? "在 Schema 中查找" : "在数据库中查找";
        objectName = "contextDatabaseSearch";
        break;
      }
      added = menu.addAction(title, this, [this, id, actionNode, handler] {
        QTimer::singleShot(0, this, [this, id, actionNode, handler] { (this->*handler)(id, actionNode); });
      });
      added->setObjectName(objectName);
      if (action == A::EditDatabase)
        added->setEnabled(idle && !readOnly);
      break;
    }
    case A::RenameNamespace: {
      added = menu.addAction(actionNode.kind == QLatin1String("schema") ? QStringLiteral("重命名 Schema") : QStringLiteral("重命名数据库"), this, [this, id, actionNode] { QTimer::singleShot(0, this, [this, id, actionNode] { openRenameNamespaceDialog(id, actionNode); }); });
      added->setObjectName(QStringLiteral("contextRenameNamespace")); added->setEnabled(!readOnly && idle); break;
    }
    case A::CopyDatabase: {
      const QString copyLabel = quesail::isCqlFamily(driver) ? QStringLiteral("拷贝键空间") : (actionNode.kind == QLatin1String("schema") ? QStringLiteral("拷贝 Schema") : QStringLiteral("拷贝数据库"));
      added = menu.addAction(copyLabel, this, [this, id, actionNode] { QTimer::singleShot(0, this, [this, id, actionNode] { openDatabaseCopyDialog(id, actionNode); }); });
      added->setObjectName(QStringLiteral("contextCopyDatabase")); break;
    }
    case A::DumpDatabaseSql: {
      if (quesail::isRedisFamily(driver)) {
        added=menu.addAction("导出逻辑库",this,[this,id,actionNode] {
          if (auto* pane=openRedisBrowser(id,actionNode.database,false)) {
            tabs_->setCurrentWidget(pane);
            pane->openTools(RedisToolsPage::DatabaseExport);
          }
        });
        added->setObjectName("contextRedisExportDatabase");
        break;
      }
      const bool cql = quesail::isCqlFamily(driver);
      auto *dump = menu.addMenu(quesail::isMongoFamily(driver) ? "导出 BSON 归档"
                                : driver==quesail::DatabaseKind::Neo4j ? "导出 Cypher 文件"
                                : cql ? "转储 CQL 文件" : "转储 SQL 文件");
      dump->setObjectName("contextDumpDatabaseSql");
      const bool db2 = driver == quesail::DatabaseKind::Db2;
      dump->setEnabled(quickBackup_.isEmpty() && (!db2 || !readOnly));
      for (bool withData : {true, false}) {
        if (!quesail::supportsDatabaseSqlDump(driver, actionNode.kind == "schema" || (actionNode.kind == "tables" && !actionNode.schema.isEmpty()), withData)) continue;
        addIconAction(*dump, withData ? Icon::Tables : Icon::Document, withData ? "结构和数据" : "仅结构", this, [this, id, actionNode, withData] { QTimer::singleShot(0, this, [this, id, actionNode, withData] { dumpDatabaseSql(id, actionNode, withData); }); })->setObjectName(withData ? "dumpDatabaseWithData" : "dumpDatabaseSchemaOnly");
      }
      if (quesail::supportsConfigurableDump(driver)) { dump->addSeparator();
        addIconAction(*dump, Icon::Settings, "自定义转储配置", this, [this, id, actionNode] { openDumpConfigDialog(id, {actionNode}, true); })->setObjectName("dumpDatabaseConfigured"); }
      break;
    }
    case A::NamespaceProperties:
      if (quesail::isRedisFamily(driver)) { added=menu.addAction("逻辑库属性",this,[this,id,actionNode] {
          if (auto* pane=openRedisBrowser(id,actionNode.database,false)) {
            tabs_->setCurrentWidget(pane);
            pane->openTools(RedisToolsPage::DatabaseProperties);
          }
        });
        added->setObjectName("contextRedisDatabaseProperties");
        break;
      }
      added = menu.addAction("属性", this, [this, id, node] { showObjectProperties(id, node); });
      added->setObjectName("contextObjectProperties");
      break;
    case A::NewQuery: {
      const auto draft = quesail::isSourceRelation(node.kind) && profile!=profiles_.cend()
          ? "SELECT * FROM "+quesail::tableQualifiedName(*profile,node)+";"
          : quesail::isMongoFamily(driver) && node.kind=="mongoCollection"
              ? quesail::mongoCatalogCommand("find",node.object) : QString{};
      const QString targetDb = (profile != profiles_.cend() && quesail::hasOlapWorkbench(driver))
          ? quesail::scopeDatabase(*profile, actionNode).database : actionNode.database;
      added = menu.addAction("新建查询", this, [this,id,targetDb,actionNode,draft] {
        newQuery(draft,id,targetDb,quesail::WorkspaceTabKind::Query,actionNode.schema);
      });
      added->setObjectName("contextNewQuery"); added->setShortcut(QKeySequence("Ctrl+Y")); added->setShortcutVisibleInContextMenu(true);
      break;
    }
    case A::VectorCommands: {
      const auto templates = quesail::vectorServiceTemplates(driver, node);
      if (templates.isEmpty()) break;
      auto *commands = menu.addMenu("向量库操作");
      for (const auto& entry : templates) {
        const auto operation = entry.command.value("operation").toString();
        const bool entityForm = operation == "insert" || operation == "upsert" || operation == "delete" ||
            operation == "setPayload" || operation == "update";
        const bool loadWeaviateDefinition = driver == quesail::DatabaseKind::Weaviate && operation == "updateCollection";
        const auto icon = operation == "insert" ? Icon::Add :
            operation == "upsert" || operation == "setPayload" || operation == "update" ? Icon::Edit :
            operation == "delete" ? Icon::Remove : entry.writes ? Icon::Settings : Icon::Search;
        auto *command = addIconAction(*commands, icon, entry.label, this, [this, id, node, entry, entityForm, loadWeaviateDefinition] {
          if (entityForm) {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
            if (profile == profiles_.cend() || profile->readOnly) return;
            const auto selected = vectorEntityForm(this, *profile, node, entry.command, entry.label);
            if (!selected) return;
            newQuery(quesail::vectorServiceCommandText(*selected), id, node.database, quesail::WorkspaceTabKind::Query, node.schema);
            runCurrent();
          } else if (loadWeaviateDefinition) {
            const auto target = databaseToolProfile(id,node);
            if (!target || target->readOnly) return;
            const auto draft = quesail::vectorServiceCommandText({{"operation","definitionJson"},{"collectionName",node.object}});
            runDatabaseJob(this, [profile=*target,draft] {
              const auto db=quesail::connectDatabase(profile);
              auto result=db->execute(draft,{2,1024*1024,256*1024},quesail::cancellation());
              if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
              if (result.truncated || result.cellTruncated || result.rows.size()!=1)
                throw std::runtime_error("集合定义已截断或不存在，请刷新目录。");
              const auto config=QJsonDocument::fromJson(result.rows.front().value(0).toString().toUtf8()).object();
              if (config.isEmpty()) throw std::runtime_error("未能读取完整的集合定义。");
              return config;
            }, [this,id,node,entry](std::optional<QJsonObject> config,const QString& error) {
              if (!config) { status_->setText(error); return; }
              auto draft = entry.command;
              draft["definition"] = *config;
              newQuery(quesail::vectorServiceCommandText(draft),id,node.database,quesail::WorkspaceTabKind::Query,node.schema);
            });
          } else {
            newQuery(quesail::vectorServiceCommandText(entry.command), id, node.database, quesail::WorkspaceTabKind::Query, node.schema);
          }
        });
        command->setEnabled(!entry.writes || !readOnly);
      }
      added = commands->menuAction();
      added->setObjectName("contextVectorCommands");
      break;
    }
    case A::KafkaCommands: {
      const bool partition=node.kind=="kafkaPartition";
      bool validPartition=false;
      const auto number=node.name.toInt(&validPartition);
      if (partition && (!validPartition || number<0)) break;
      auto *commands=addIconMenu(menu,Icon::Message,"Kafka 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request,bool writes) {
        request["topic"]=node.object;
        auto* action=addIconAction(*commands,icon,label,this,[this,id,node,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id,node.database);
        });
        action->setEnabled(!writes || !readOnly);
      };
      if (node.kind == "kafkaTopics" || !partition) {
        auto *createAct = addIconAction(*commands, Icon::Add, QStringLiteral("新建 Topic"), this, [this, id, node] {
          quesail::ui::Dialog dialog(this);
          dialog.setObjectName(QStringLiteral("createKafkaTopicDialog"));
          dialog.setWindowTitle(QStringLiteral("新建 Kafka Topic"));
          dialog.resize(420, 220);
          auto *layout = new QVBoxLayout(&dialog);
          auto *form = new QFormLayout;
          auto *nameInput = new quesail::ui::TextInput(&dialog);
          nameInput->setObjectName(QStringLiteral("kafkaTopicNameInput"));
          nameInput->setPlaceholderText(QStringLiteral("例如 orders.events"));
          form->addRow(QStringLiteral("Topic 名称"), nameInput);
          auto *partInput = new quesail::ui::NumberInput(&dialog);
          partInput->setObjectName(QStringLiteral("kafkaTopicPartitionsInput"));
          partInput->setRange(1, 10000);
          partInput->setValue(3);
          form->addRow(QStringLiteral("分区数"), partInput);
          auto *repInput = new quesail::ui::NumberInput(&dialog);
          repInput->setObjectName(QStringLiteral("kafkaTopicReplicationInput"));
          repInput->setRange(1, 100);
          repInput->setValue(1);
          form->addRow(QStringLiteral("副本因子"), repInput);
          layout->addLayout(form);
          auto *buttons = new quesail::ui::FormButtons(&dialog);
          buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
          layout->addWidget(buttons);
          connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
          connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
          if (dialog.exec() != QDialog::Accepted)
            return;
          const QString topicName = nameInput->text().trimmed();
          if (topicName.isEmpty())
            return;
          const QJsonObject cmd{
              {QStringLiteral("operation"), QStringLiteral("create_topic")},
              {QStringLiteral("topic"), topicName},
              {QStringLiteral("partitions"), partInput->value()},
              {QStringLiteral("replication_factor"), repInput->value()},
              {QStringLiteral("confirm"), topicName},
          };
          newQuery(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented)), id, node.database);
        });
        createAct->setEnabled(!readOnly);
        if (node.kind == "kafkaTopics") {
          added = commands->menuAction();
          added->setObjectName("contextKafkaCommands");
          break;
        }
        commands->addSeparator();
      }
      if (partition) {
        draft(Icon::Search,"按位点预览",{{"operation","preview"},{"partition",number},{"offset","earliest"}},false);
        draft(Icon::Search,"按消息键筛选",{{"operation","preview"},{"partition",number},{"offset","earliest"},
              {"key",""}},false);
      } else {
        draft(Icon::Query,"订阅新消息",{{"operation","subscribe"},{"from","latest"},{"seconds",5}},false);
        draft(Icon::Views,"订阅保留消息",{{"operation","subscribe"},{"from","earliest"},{"seconds",5}},false);
      }
      QJsonObject publish{{"operation","publish"},{"value",""},{"confirm",""}};
      if (partition) publish["partition"]=number;
      draft(Icon::Export,"发布消息",publish,true);
      added=commands->menuAction();
      added->setObjectName("contextKafkaCommands");
      break;
    }
    case A::SalesforceQuery:
      added=addIconAction(menu,Icon::Query,"查询对象记录",this,[this,id,node] {
        newQuery("SELECT FIELDS(ALL) FROM "+node.object+" LIMIT 100",id);
      });
      break;
    case A::MqttCommands: {
      auto* commands=addIconMenu(menu,Icon::Message,"MQTT 消息");
      const auto filter=node.kind=="mqttTopic"?node.object:QString("#");
      const auto draft=[&](Icon icon,const QString& label,const QJsonObject& request,bool writes=false) {
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      draft(Icon::Views,"预览保留消息",{{"operation","subscribe"},{"filter",filter},{"retainedOnly",true},{"seconds",3}});
      draft(Icon::Query,"订阅消息",{{"operation","subscribe"},{"filter",filter},{"seconds",5}});
      draft(Icon::Export,"发布消息",{{"operation","publish"},{"topic",node.kind=="mqttTopic"?node.object:QString{}},
            {"confirm",""},{"body",""},{"retain",false}},true);
      commands->addSeparator();
      addIconAction(*commands, Icon::Add, QStringLiteral("添加持久订阅 Topic"), this, [this, id, item] {
        bool ok = false;
        const QString filter = QInputDialog::getText(
            this, QStringLiteral("添加持久订阅 Topic"),
            QStringLiteral("Topic Filter（支持 + 和 #）："),
            QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok)
          return;
        if (!quesail::addSavedMqttTopic(id, filter)) {
          quesail::ui::MessageDialog::warning(this, QStringLiteral("Topic 无效"),
              QStringLiteral("请输入有效的 MQTT Topic Filter（不支持共享订阅前缀）。"));
          return;
        }
        navigation_->expandCatalog(item, true);
      });
      if (node.kind == "mqttTopic" && quesail::loadSavedMqttTopics(id).contains(node.object)) {
        addIconAction(*commands, Icon::Remove, QStringLiteral("移除已保存订阅"), this, [this, id, item, node] {
          quesail::removeSavedMqttTopic(id, node.object);
          if (auto *topicsNode = item ? item->parent() : nullptr)
            navigation_->expandCatalog(topicsNode, true);
        });
      }
      added=commands->menuAction();
      added->setObjectName("contextMqttCommands");
      break;
    }
    case A::PubSubCommands: {
      auto* commands=addIconMenu(menu,Icon::Message,"Pub/Sub 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request) {
        request["resource"]=node.object;
        request["confirm"]="";
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!readOnly);
        if (request.value("operation")=="pull")
          action->setToolTip("读取会暂时占用消息，确认截止后可能重新投递。");
      };
      if (node.kind=="pubSubTopic") {
        draft(Icon::Query,"临时订阅新消息",{{"operation","subscribe"},{"seconds",10},{"count",10}});
        draft(Icon::Export,"发布消息",{{"operation","publish"},{"body",""}});
      } else {
        draft(Icon::Views,"预览一批消息",{{"operation","pull"},{"count",10},{"seconds",10}});
        draft(Icon::Search,"按消息 ID 过滤接收结果",{{"operation","pull"},{"messageId",""},{"count",20}});
      }
      added=commands->menuAction();
      added->setObjectName("contextPubSubCommands");
      break;
    }
    case A::ServiceBusCommands: {
      if (!quesail::serviceBusMessageWorkerAvailable()) break;
      auto* commands=addIconMenu(menu,Icon::Message,"Service Bus 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request,bool publish=false) {
        if (node.kind=="serviceBusQueue") request["queue"]=node.name;
        if (node.kind=="serviceBusTopic") request["topic"]=node.name;
        if (node.kind=="serviceBusSubscription") {
          request["topic"]=node.schema.section('/',-1);
          request["subscription"]=node.name;
        }
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!publish || !readOnly);
      };
      if (node.kind!="serviceBusTopic") {
        draft(Icon::Views,"预览消息",{{"operation","peek"},{"fromSequence","0"},{"count",20}});
        draft(Icon::Search,"按消息 ID 过滤",{{"operation","peek"},{"messageId",""},{"fromSequence","0"},{"count",100}});
        draft(Icon::Query,"从序号跟踪消息",{{"operation","follow"},{"fromSequence","0"},{"seconds",10}});
      }
      if (node.kind!="serviceBusSubscription")
        draft(Icon::Export,"发布消息",{{"operation","publish"},{"body",""},{"confirm",""}},true);
      added=commands->menuAction();
      added->setObjectName("contextServiceBusCommands");
      break;
    }
    case A::SqsCommands: {
      auto* commands=addIconMenu(menu,Icon::Message,"SQS 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request) {
        request["resource"]=node.object;
        request["confirm"]="";
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!readOnly);
        if (request.value("operation")!="publish") action->setToolTip("接收会增加消息的接收次数。");
      };
      draft(Icon::Views,"接收预览",{{"operation","preview"},{"count",5}});
      draft(Icon::Search,"按消息 ID 过滤接收结果",{{"operation","preview"},{"messageId",""},{"count",10}});
      draft(Icon::Query,"等待并接收一批消息",{{"operation","subscribe"},{"wait",10},{"count",5}});
      QJsonObject publish{{"operation","publish"},{"body",""}};
      if (node.name.endsWith(".fifo")) publish["groupId"]="";
      draft(Icon::Export,"发布消息",publish);
      added=commands->menuAction();
      added->setObjectName("contextSqsCommands");
      break;
    }
    case A::ArtemisCommands: {
      auto* commands=addIconMenu(menu,Icon::Message,"Artemis 消息");
      const bool queue=node.kind=="artemisQueue";
      const auto draft=[&](Icon icon,const QString& label,const QJsonObject& request,bool writes=false) {
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      if (queue) {
        draft(Icon::Views,"浏览队列消息",{{"operation","browse"},{"resource",node.object},{"page",1},{"count",25}});
        draft(Icon::Search,"按用户消息 ID 查找",{{"operation","browse"},{"resource",node.object},{"messageId",""}});
        draft(Icon::Users,"查看队列消费者",{{"operation","consumers"},{"resource",node.object}});
      } else if (quesail::artemisSubscriptionAvailable())
        draft(Icon::Query,"临时订阅组播消息",{{"operation","subscribe"},{"address",node.object},
            {"confirm",""},{"seconds",5}},true);
      draft(Icon::Export,queue?"发布到队列":"发布到地址",{{"operation","publish"},{"resource",node.object},
            {"target",queue?"queue":"address"},{"confirm",""},{"body",""}},true);
      added=commands->menuAction();
      added->setObjectName("contextArtemisCommands");
      break;
    }
    case A::NatsCommands: {
      auto* commands=addIconMenu(menu,Icon::Message,"JetStream 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request,bool writes=false) {
        request["stream"]=node.object;
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      draft(Icon::Views,"预览保留消息",{{"operation","preview"},{"count",20}});
      draft(Icon::Search,"按消息序号预览",{{"operation","preview"},{"sequence","1"}});
      draft(Icon::Search,"按 Subject 预览",{{"operation","preview"},{"subject",""},{"count",20}});
      draft(Icon::Query,"订阅新消息",{{"operation","follow"},{"seconds",5}});
      draft(Icon::Export,"发布消息",{{"operation","publish"},{"subject",""},{"confirm",""},{"data",""}},true);
      added=commands->menuAction();
      added->setObjectName("contextNatsCommands");
      break;
    }
    case A::RabbitMqCommands: {
      auto *commands=addIconMenu(menu,Icon::Message,"RabbitMQ 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request,bool writes=true) {
        request["vhost"]=node.schema;
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      if (node.kind=="rabbitQueue") {
        if (node.detail=="classic")
          draft(Icon::Views,"预览消息并重新入队",{{"resource","messages"},{"name",node.object},{"confirm",""},{"count",10}});
        if (node.detail=="stream" && quesail::rabbitMqStreamAvailable()) {
          draft(Icon::Query,"订阅新消息",{{"resource","subscribe"},{"name",node.object},{"offset","next"},{"seconds",5}},false);
          draft(Icon::Views,"按位点查看 Stream",{{"resource","subscribe"},{"name",node.object},{"offset","first"},{"count",10}},false);
        }
        draft(Icon::Export,"发布到队列",{{"resource","publish"},{"name",""},{"key",node.object},{"confirm",""},{"payload",""}});
      } else {
        draft(Icon::Export,"发布到交换机",{{"resource","publish"},{"name",node.object},{"key",""},{"confirm",""},{"payload",""}});
      }
      added=commands->menuAction();
      added->setObjectName("contextRabbitMqCommands");
      break;
    }
    case A::RocketMqCommands: {
      auto *commands=addIconMenu(menu,Icon::Message,"RocketMQ 消息");
      const auto draft=[&](Icon icon,const QString& label,QJsonObject request,bool writes=false) {
        request["topic"]=node.object;
        if (request.value("op")!="messages") {
          request["broker"]=node.tableProperties.value("broker").toString();
          request["queue"]=node.tableProperties.value("queue").toInt();
        }
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      draft(Icon::Search,"按消息键查找",{{"op","messages"},{"key",""}});
      if (node.kind=="rocketQueue") {
        draft(Icon::Views,"按位点预览",{{"op","preview"},{"offset","earliest"},{"count",16}});
        draft(Icon::Query,"连续预览新消息",{{"op","follow"},{"offset","latest"},{"seconds",5}});
        draft(Icon::Export,"发布消息",{{"op","publish"},{"body",""},{"confirm",""}},true);
      }
      added=commands->menuAction();
      added->setObjectName("contextRocketMqCommands");
      break;
    }
    case A::PulsarCommands: {
      if (!quesail::pulsarMessageTransportAvailable()) break;
      auto *commands=addIconMenu(menu,Icon::Message,"Pulsar 消息");
      const auto openDraft=[&](Icon icon,const QString& label,QJsonObject request,bool writes=false) {
        request["topic"]=node.object;
        auto* action=addIconAction(*commands,icon,label,this,[this,id,request] {
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id);
        });
        action->setEnabled(!writes || !readOnly);
      };
      openDraft(Icon::Query,"订阅新消息",{{"operation","read"},{"messageId","latest"},{"seconds",5}});
      if (node.object.startsWith("persistent://")) {
        openDraft(Icon::Views,"查看保留消息",{{"operation","read"},{"messageId","earliest"},{"seconds",5}});
        openDraft(Icon::Search,"按消息键筛选",{{"operation","read"},{"messageId","earliest"},{"key",""},{"seconds",5}});
        openDraft(Icon::Search,"从消息 ID 继续",{{"operation","read"},{"messageId",""},{"seconds",5}});
      }
      openDraft(Icon::Export,"发布消息",{{"operation","publish"},{"payload",""},{"confirm",""}},true);
      added=commands->menuAction();
      added->setObjectName("contextPulsarCommands");
      break;
    }
    case A::NacosCommands: {
      const auto edit=[&](Icon icon,const QString& title,const QString& operation) {
        auto* action=addIconAction(menu,icon,title,this,[this,id,node,operation,refreshSearch] {
          openNacosEditor(id,node,operation,refreshSearch);
        });
        action->setEnabled(idle && !readOnly);
      };
      const auto query=[&](Icon icon,const QString& title,QJsonObject command) {
        addIconAction(menu,icon,title,this,[this,id,node,command=std::move(command)] {
          newQuery(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)),id,node.database);
          runCurrent();
        });
      };
      if (node.kind=="nacosNamespaces") edit(Icon::Add,"新建命名空间","createNamespace");
      else if (node.kind=="nacosNamespace") {
        edit(Icon::Add,"新增配置","createConfig");
        query(Icon::Info,"查看命名空间属性",{{"operation","namespace"},{"namespaceId",node.database}});
        if (node.database!="public") {
          edit(Icon::Edit,"编辑命名空间","updateNamespace");
          edit(Icon::Remove,"删除空命名空间","deleteNamespace");
        }
      } else {
        const bool pinned = quesail::isNacosConfigPinned(id, node.database, node.schema, node.object);
        addIconAction(menu, Icon::Locate, pinned ? "取消置顶配置" : "置顶配置", this,
                      [this, id, node, item] {
                        quesail::togglePinnedNacosConfig(id, node.database, node.schema, node.object);
                        if (item && item->parent())
                          navigation_->expandCatalog(item->parent(), true, false);
                      });
        edit(Icon::Edit,"编辑配置","updateConfig");
        edit(Icon::Edit,"重命名配置","renameConfig");
        edit(Icon::Remove,"删除配置","deleteConfig");
        auto history=quesail::nacosNodeCommand(node);
        history["operation"]="history";
        query(Icon::Document,"配置发布历史",history);
      }
      break;
    }
    case A::ConsulAclCommands: {
      const auto add=[&](Icon icon,const QString& label,const QString& operation) {
        auto* action=addIconAction(menu,icon,label,this,[this,id,node,operation] {
          openConsulAclEditor(id,node,operation);
        });
        action->setEnabled(idle && !readOnly);
        return action;
      };
      if (node.object.isEmpty()) added=add(Icon::Add,"创建 ACL 对象","aclCreate");
      else {
        add(Icon::Edit,"编辑 ACL 对象","aclUpdate");
        added=add(Icon::Remove,"删除 ACL 对象","aclDelete");
      }
      break;
    }
    case A::EtcdKeyCommands: {
      auto *commands = addIconMenu(menu,Icon::Key,node.kind=="etcdStatus" ? "服务状态" : "键操作");
      const auto openCommand = [this,id,node](const QJsonObject& command) {
        newQuery(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)),id,node.database,
                 quesail::WorkspaceTabKind::Query,node.schema);
        runCurrent();
      };
      if (driver==quesail::DatabaseKind::Consul) {
        const auto edit=[&](Icon icon,const QString& label,const QString& operation) {
          auto* entry=addIconAction(*commands,icon,label,this,[this,id,node,operation,refreshSearch] {
            openEtcdKeyEditor(id,node,operation,refreshSearch);
          });
          entry->setEnabled(idle && !readOnly);
        };
        if (node.kind=="consulKey") {
          edit(Icon::Edit,"编辑键","update");
          edit(Icon::Remove,"删除键","delete");
        } else {
          edit(Icon::Add,"新增键","create");
          addIconAction(*commands,Icon::Views,"查看前缀键值",this,[openCommand,node] {
            openCommand({{"operation","list"},{"prefix",node.object}});
          });
          if (node.kind=="consulPrefix" && !node.object.isEmpty()) {
            addIconAction(*commands,Icon::Info,"读取同名键",this,[openCommand,node] {
              openCommand({{"operation","get"},{"key",node.object}});
            });
          }
        }
      } else if (node.kind=="etcdStatus") {
        addIconAction(*commands,Icon::Info,"查看成员状态",this,[openCommand] { openCommand({{"operation","memberStatus"}}); });
        addIconAction(*commands,Icon::Check,"检查健康状态",this,[openCommand] { openCommand({{"operation","health"}}); });
      } else {
        const auto edit = [&](Icon icon,const QString& label,const QString& operation) {
          auto *entry=addIconAction(*commands,icon,label,this,[this,id,node,operation,refreshSearch] {
            openEtcdKeyEditor(id,node,operation,refreshSearch);
          });
          entry->setEnabled(idle && !readOnly);
        };
        QJsonObject watch{{"operation","watch"}};
        if (node.kind=="etcdKey") {
          edit(Icon::Edit,"编辑键","update");
          edit(Icon::Remove,"删除键","delete");
          if (!node.key.isEmpty()) watch["key_b64"]=node.key;
          else watch["key"]=node.object;
        } else {
          edit(Icon::Add,"新增键","create");
          if (driver==quesail::DatabaseKind::EtcdV2) {
            edit(Icon::NewFolder,"新增目录","createDirectory");
            if (node.kind=="etcdDirectory" && node.object!="/")
              edit(Icon::Remove,"删除空目录","deleteDirectory");
          }
          watch["prefix"]=node.schema;
        }
        addIconAction(*commands,Icon::Run,node.kind=="etcdKey" ? "监听此键" :
                      driver==quesail::DatabaseKind::EtcdV2 ? "监听目录" : "监听此前缀",this,
                      [openCommand,watch] { openCommand(watch); });
      }
      added=commands->menuAction();
      added->setObjectName("contextEtcdKeyCommands");
      break;
    }
    case A::ZooKeeperCommands: {
      auto *commands=addIconMenu(menu,Icon::Network,"节点操作");
      const auto edit=[&](Icon icon,const QString& label,const QString& operation) {
        auto *entry=addIconAction(*commands,icon,label,this,[this,id,node,operation,refreshSearch] {
          openZooKeeperEditor(id,node,operation,refreshSearch);
        });
        entry->setEnabled(idle && !readOnly);
      };
      edit(Icon::Add,"新建子节点","create");
      edit(Icon::Edit,"编辑节点数据","set");
      edit(Icon::Protection,"编辑 ACL","setAcl");
      if (node.object!="/") edit(Icon::Remove,"删除空节点","delete");
      commands->addSeparator();
      const auto inspect=[&](Icon icon,const QString& label,const QString& operation) {
        addIconAction(*commands,icon,label,this,[this,id,node,operation] {
          const QJsonObject request{{"operation",operation},{"path",node.object}};
          newQuery(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Indented)),id,node.database,
                   quesail::WorkspaceTabKind::Query,node.schema);
          runCurrent();
        });
      };
      inspect(Icon::Info,"查看节点状态","stat");
      inspect(Icon::Protection,"查看 ACL","acl");
      inspect(Icon::Run,"监听节点变化","watch");
      inspect(Icon::Run,"监听子节点变化","watchChildren");
      added=commands->menuAction();
      added->setObjectName("contextZooKeeperCommands");
      break;
    }
    case A::NewTableChild:
    case A::EditTableChild:
    case A::DeleteTableChild:
    case A::EnableTableChild:
    case A::DisableTableChild: {
      const bool hasTable = relationKind(item) == "table";
      auto label = kind == "primaryKey" || kind == "primaryKeys" ? quesail::trText(QStringLiteral("主键"))
                   : kind == "columns" || kind == "column"     ? quesail::trText(QStringLiteral("字段"))
                   : kind == "indexes" || kind == "index"      ? quesail::trText(QStringLiteral("索引"))
                   : kind == "foreignKeys" || kind == "foreignKey"
                       ? quesail::trText(QStringLiteral("外键"))
                   : kind == "checks" || kind == "check"       ? quesail::trText(QStringLiteral("检查"))
                                                               : quesail::trText(QStringLiteral("触发器"));
      const int op = action == A::NewTableChild       ? 1
                     : action == A::DeleteTableChild  ? 2
                     : action == A::EnableTableChild  ? 3
                     : action == A::DisableTableChild ? 4
                                                      : 0;
      auto text = (op == 1   ? quesail::trText(QStringLiteral("新建%1"))
                   : op == 2 ? quesail::trText(QStringLiteral("删除%1"))
                   : op == 3 ? quesail::trText(QStringLiteral("启用%1"))
                   : op == 4 ? quesail::trText(QStringLiteral("禁用%1"))
                             : quesail::trText(QStringLiteral("设计%1")))
                      .arg(label);
      if (op==2 && kind=="primaryKey" && driver==quesail::DatabaseKind::CockroachDb)
        text = quesail::trText(QStringLiteral("移除显式主键（使用自动行 ID）"));
      auto *childAction = menu.addAction(
          text, this, [this, item, op] { editTableChild(item, op); });
      childAction->setObjectName(op == 1   ? "contextNewTableChild"
                                 : op == 2 ? "contextDeleteTableChild"
                                           : "contextEditTableChild");
      childAction->setEnabled(hasTable && idle && (op == 0 || !readOnly));
      break;
    }
    case A::NewTable:
      added = menu.addAction(kind == "tdStables" ? "新建超级表" : kind == "timescaleHypertables" ? "新建超表" : "新建表", this,
                             [this, item] { openTableDesigner(item, false); });
      added->setEnabled(!readOnly && idle);
      added = nullptr;
      break;
    case A::AlterTable:
      added = menu.addAction(driver==quesail::DatabaseKind::Tdengine &&
          node.tableProperties.value("tdengineTableKind")=="CHILD_TABLE" ? "修改所属超级表" : "修改表", this,
                             [this, item] { openTableDesigner(item, true); });
      added->setEnabled(!readOnly && idle);
      added = nullptr;
      break;
    case A::Refresh:
      appendFolderBatchSqlMenu(menu, id, actionNode);
      added = menu.addAction("刷新", this, [this, item, refreshSearch, driver, id, node, group] {
        if (refreshSearch) {
          refreshSearch();
          return;
        }
        if (group || node.kind == "snippetGroup" || node.kind == "querySnippets") {
          navigation_->expandCatalog(item, true);
          return;
        }
        auto *target = item;
        if (target && !target->data(0, Qt::UserRole + 2)
                           .value<quesail::CatalogNode>()
                           .expandable)
          target = target->parent();
        if (target) {
          if (quesail::supportsVectorService(driver)) service_.invalidateMetadata(id, node.database, false);
          navigation_->expandCatalog(target, true);
          target->setExpanded(true);
        }
      });
      added->setShortcut(QKeySequence("Ctrl+R"));
      added->setShortcutVisibleInContextMenu(true);
      break;
    case A::CopyName:
      menu.addAction("复制名称", this,
                     [node] { QApplication::clipboard()->setText(node.name); });
      break;
    case A::Preview:
      if (quesail::isNonDatabaseConnection(driver)) {
        added = menu.addAction("打开", this, [this, id, node] { openInfraNode(id, node); });
        break;
      }
      if (quesail::supportsVectorService(driver) && node.kind.startsWith("vector")) {
        const auto label = kind == "vectorCollection" || kind == "vectorPartition" ? "预览实体" :
            kind == "vectorIndex" ? "查看索引" : "查看目录";
        added = menu.addAction(label, this, [this, item] { openObject(item, false); });
        break;
      }
      added = menu.addAction(driver == quesail::DatabaseKind::ZooKeeper ? "查看节点数据" : driver == quesail::DatabaseKind::Kafka ? "查看 Kafka 数据" : quesail::isEtcd(driver) ? "查看键值" : driver == quesail::DatabaseKind::RabbitMq ? "查看管理指标" : kind == "table" ? "打开表" : kind == "redisKey" ? "查看键" : kind == "mongoCollection" ? "预览集合" : "预览前 100 行", this,
                             [this, item] { openObject(item, false); });
      break;
    case A::NewSourceList: {
      auto *objects = menu.addMenu("新建对象");
      objects->setObjectName("contextNewSourceObjects");
      objects->setEnabled(idle && sourceWritable);
      for (const auto& object : {QString("view"), QString("materializedView"), QString("function"), QString("procedure"), QString("trigger"), QString("sequence"), QString("streamSource"), QString("streamSink")}) {
        if (!quesail::supportsSourceDesign(driver, object)) continue;
        if ((driver == quesail::DatabaseKind::MySQL || driver == quesail::DatabaseKind::GBase8a) &&
            object == "materializedView") continue;
        if(object=="sequence" && profile!=profiles_.cend() && !quesail::supportsSequences(*profile))continue;
        auto target = actionNode;
        target.kind = object;
        addIconAction(*objects, objectKindActionIcon(object), quesail::catalogObjectTypeName(object), this,
                           [this, id, target] { if(target.kind=="sequence") openSequencePane(id,target,false); else openSource(id, target, false); });
      }
      break;
    }
    case A::NewPackageBody: {
      added=menu.addAction("新建 / 打开包体",this,[this,id,actionNode]{
        auto body=actionNode;body.kind="packageBody";body.name="包体";body.expandable=false;
        // Resolve existence in the worker before choosing creation or editing.
        openPackageBody(id,body);
      });
      added->setEnabled(idle && sourceWritable);
      added=nullptr;
      break;
    }
    case A::NewSequence:
    case A::EditSequence:
      added = menu.addAction(action == A::NewSequence ? "新建序列" : !quesail::supportsSequenceAlter(driver) || readOnly || actionNode.detail=="TIME" || actionNode.detail=="GROUP" ? "查看序列参数" : "可视化编辑参数", this,
          [this,id,actionNode,action] { openSequencePane(id,actionNode,action==A::EditSequence); });
      added->setObjectName(action==A::NewSequence ? "contextNewSequence" : "contextEditSequence");
      added->setEnabled(idle && (action==A::EditSequence || sourceWritable));
      added=nullptr;
      break;
    case A::NewSource: {
      if (kind == "externalCatalogs" && quesail::hasOlapWorkbench(driver)) {
        auto *act = menu.addAction(olapCatalogActionLabel(action, node, nullptr), this, [this, item, action] { handleOlapCatalogAction(item, action); });
        act->setObjectName("contextNewOlapCatalog"); act->setEnabled(idle && !readOnly); break;
      }
      if ((kind == "events" || kind == "event") && quesail::supportsMysqlEvents(driver)) {
        auto *act = menu.addAction("新建事件", this, [this, id, actionNode] {
          quesail::MysqlEventDefinition def;
          def.database = actionNode.database;
          def.schema = actionNode.schema;
          openMysqlEventEditor(id, actionNode, def, nullptr, {});
        });
        act->setObjectName("contextNewEvent");
        act->setEnabled(idle && sourceWritable);
        break;
      }
      if (quesail::isExtendedObjectFolderKind(kind) || quesail::isExtendedObjectKind(kind)) {
        const auto label = quesail::trText(QStringLiteral("新建%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind)));
        auto *act = menu.addAction(label, this, [this, id, actionNode, profile] {
          if (profile == profiles_.cend()) return;
          const auto sql = quesail::extendedObjectCreateTemplate(*profile, actionNode);
          newQuery(sql, id, actionNode.database, quesail::WorkspaceTabKind::Query, actionNode.schema);
        });
        act->setObjectName("contextNewExtendedObject");
        act->setEnabled(idle && sourceWritable);
        break;
      }
      if (driver == quesail::DatabaseKind::TimescaleDb && (kind=="timescaleAggregates" ||
          node.tableProperties.value("timescaleContinuous").toBool())) {
        auto target=node;
        target.kind="materializedView";
        target.tableProperties["timescaleContinuous"]=true;
        menu.addAction("新建连续聚合",this,[this,id,target]{openSource(id,target,false);})
            ->setEnabled(idle && sourceWritable);
        break;
      }
      auto object = kind;
      if (object.endsWith('s')) object.chop(1);
      menu.addAction(object=="sequence" ? quesail::trText(QStringLiteral("新建序列（SQL 定义）"))
                                        : quesail::trText(QStringLiteral("新建%1")).arg(quesail::trText(quesail::catalogObjectTypeName(object))),
                     this, [this, item] { openSource(item, false); })
          ->setEnabled(idle && sourceWritable);
      break;
    }
    case A::EditPackageSplit:
      if (kind == "packages") {
        added = menu.addAction("并排新建包头与包体", this,
                               [this, id, actionNode] { openNewPackageSplit(id, actionNode); });
        added->setObjectName("contextNewPackageSplit");
        added->setEnabled(idle && sourceWritable);
        added = nullptr;
      } else {
        added = menu.addAction("并排编辑包头与包体", this,
                               [this, id, actionNode] { openPackageSplit(id, actionNode); });
        added->setObjectName("contextEditPackageSplit");
      }
      break;
    case A::EditSource:
      if (kind == "event") {
        added = menu.addAction("编辑事件", this, [this, id, actionNode] { openMysqlEventList(id, actionNode, true); });
      } else if (quesail::isExtendedObjectKind(kind)) {
        added = menu.addAction("编辑定义", this, [this, id, actionNode] { openExtendedObjectEditor(id, actionNode); });
        added->setObjectName("contextEditExtendedObject"); added->setEnabled(idle && sourceWritable);
      } else {
        added = menu.addAction(quesail::isPackageMember(actionNode)?"编辑所属包体":kind=="sequence"?"编辑定义":kind=="materializedView" && quesail::supportsMaterializedViewRevision(driver)?"打开定义 / 另存新版":"设计 / 编辑定义", this, [this, id, actionNode] { openSource(id, actionNode, true); });
      } break;
    case A::DropSource:
      added = menu.addAction(quesail::isCqlFamily(driver) && kind == "view"
                                 ? quesail::trText(QStringLiteral("删除物化视图"))
                                 : quesail::trText(QStringLiteral("删除%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind))),
                             this, [this, item] { dropSource(item); });
      added->setObjectName("contextDropObject");
      added->setEnabled(idle && sourceWritable);
      added = nullptr;
      break;
    case A::DropCascade:
      added = menu.addAction(kind=="database" && driver==quesail::DatabaseKind::CustomPostgres
        ? quesail::trText(QStringLiteral("强制删除数据库")) : kind=="database" && driver==quesail::DatabaseKind::Neo4j
        ? quesail::trText(QStringLiteral("删除数据库及其别名")) : quesail::trText(QStringLiteral("级联删除%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind))), this,
        [this, item, id, actionNode, kind] {
          if (kind == "table") tableTaskDialog(item, quesail::TableAction::Drop, {}, true, true);
          else if (kind == "schema" || kind == "database") dropNamespaceDialog(item, true);
          else changeObject(id, actionNode, quesail::CatalogObjectChange::DropCascade);
        });
      added->setObjectName("contextCascadeDrop");
      added->setEnabled(idle && sourceWritable);
      added = nullptr;
      break;
    case A::DesignGraphObject: {
      if (driver==quesail::DatabaseKind::NebulaGraph) {
        using SpaceAction=quesail::NebulaSpaceAction;
        using SchemaAction=quesail::NebulaSchemaAction;
        const bool space=kind=="connection" || kind=="nebulaSpace";
        const bool existing=kind=="nebulaSpace" || kind=="nebulaTag" || kind=="nebulaEdge";
        const bool edge=kind=="nebulaEdges" || kind=="nebulaEdge";
        auto *action=addIconAction(menu,Icon::Edit,space?"图空间操作":"图结构设计",this,[this,id,node,space,existing,edge] {
          quesail::ui::Dialog dialog(this);
          dialog.setWindowTitle(space?"NebulaGraph 图空间":"NebulaGraph 图结构设计");
          dialog.resize(550,375);
          auto *form=new QFormLayout(&dialog);
          auto *mode=new quesail::ui::Select(&dialog);
          if (space) {
            mode->addItem("新建图空间",int(SpaceAction::Create));
            if (existing) {
              mode->clear();
              mode->addItem("复制图空间结构",int(SpaceAction::CloneSchema));
              mode->addItem("删除图空间",int(SpaceAction::Drop));
            }
          } else if (existing) {
            mode->addItem("添加属性",int(SchemaAction::AddProperty));
            mode->addItem("修改属性类型",int(SchemaAction::ChangeProperty));
            mode->addItem("删除属性",int(SchemaAction::DropProperty));
            mode->addItem(edge?"删除边类型":"删除标签",int(SchemaAction::Drop));
          } else {
            mode->addItem(edge?"新建边类型":"新建标签",int(SchemaAction::Create));
          }
          auto *name=new QLineEdit(!space && existing ? node.object : QString{},&dialog);
          name->setReadOnly(!space && existing);
          form->addRow("操作",mode);
          form->addRow("名称",name);
          auto *partitions=new QSpinBox(&dialog);
          auto *replicas=new QSpinBox(&dialog);
          auto *vid=new QSpinBox(&dialog);
          partitions->setRange(1,65536);
          partitions->setValue(15);
          replicas->setRange(1,9);
          replicas->setSingleStep(2);
          vid->setRange(0,4096);
          vid->setSpecialValueText("INT64");
          auto *field=new QLineEdit(&dialog);
          auto *type=new quesail::ui::Select(&dialog);
          type->setEditable(true);
          type->addItems({"STRING","INT64","BOOL","DOUBLE","TIMESTAMP","DATE","DATETIME","FIXED_STRING(32)"});
          auto *nullable=new QCheckBox("允许 NULL",&dialog);
          nullable->setChecked(true);
          if (space && !existing) {
            form->addRow("分区数",partitions);
            form->addRow("副本数",replicas);
            form->addRow("点 ID 长度",vid);
          } else if (!space) {
            form->addRow("属性名",field);
            form->addRow("属性类型",type);
            form->addRow(nullable);
          }
          auto *preview=new QPlainTextEdit(&dialog);
          preview->setReadOnly(true);
          form->addRow("nGQL 预览",preview);
          auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
          buttons->button(QDialogButtonBox::Ok)->setText("打开 nGQL 草稿");
          form->addRow(buttons);
          const auto update=[&] {
            const auto selected=mode->currentData().toInt();
            name->setEnabled(!space || selected!=int(SpaceAction::Drop));
            field->setEnabled(selected!=int(SchemaAction::Drop));
            type->setEnabled(field->isEnabled() && selected!=int(SchemaAction::DropProperty));
            nullable->setEnabled(type->isEnabled());
            try {
              preview->setPlainText(space ?
                quesail::nebulaSpaceDdl(SpaceAction(selected),selected==int(SpaceAction::Drop)?node.database:name->text().trimmed(),
                    node.database,partitions->value(),replicas->value(),vid->value()) :
                quesail::nebulaSchemaDdl(SchemaAction(selected),edge,name->text().trimmed(),
                    field->text().trimmed(),type->currentText(),nullable->isChecked()));
              buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
            } catch (const std::exception& error) {
              preview->setPlainText(QString::fromUtf8(error.what()));
              buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
            }
          };
          connect(mode,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,update);
          connect(type,&QComboBox::currentTextChanged,&dialog,update);
          for (auto *input : {name,field}) connect(input,&QLineEdit::textChanged,&dialog,update);
          for (auto *input : {partitions,replicas,vid}) connect(input,qOverload<int>(&QSpinBox::valueChanged),&dialog,update);
          connect(nullable,&QCheckBox::toggled,&dialog,update);
          connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
          connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
          update();
          if (dialog.exec()==QDialog::Accepted) newQuery(preview->toPlainText(),id,space?QString{}:node.database);
        });
        action->setEnabled(idle && !readOnly);
        break;
      }
      using D = quesail::Neo4jSchemaAction;
      auto *design=addIconMenu(menu,Icon::Edit,"图对象操作");
      design->setEnabled(idle && !readOnly && node.database!="system");
      if (kind=="neoIndex" || kind=="neoConstraint") {
        const bool index=kind=="neoIndex";
        auto *drop=addIconAction(*design,Icon::Remove,index?"生成删除索引语句":"生成删除约束语句",this,[this,id,node,index] {
          try {
            newQuery(quesail::neo4jSchemaDdl(index?D::DropIndex:D::DropConstraint,false,{},node.object,{}),id,node.database);
          } catch (const std::exception& error) {
            showError("无法生成 Cypher",QString::fromUtf8(error.what()));
          }
        });
        drop->setEnabled(!index || node.tableProperties.value("neoOwner").toString().isEmpty());
        break;
      }
      const bool isToken=kind=="neoLabel" || kind=="neoType";
      const bool relationship=kind=="neoType" || kind=="neoTypes";
      if (isToken) {
        addIconAction(*design,Icon::Query,relationship?"生成新建关系语句":"生成新建节点语句",this,[this,id,node,relationship] {
          try {
            const auto label=quesail::neo4jIdentifier(node.object);
            const auto query=relationship ?
              "MATCH (source), (target)\nWHERE elementId(source) = 'source-id' AND elementId(target) = 'target-id'\n"
              "CREATE (source)-[item:"+label+"]->(target)\nRETURN item" :
              "CREATE (item:"+label+" {})\nRETURN item";
            newQuery(query,id,node.database);
          } catch (const std::exception& error) { showError("无法生成 Cypher",QString::fromUtf8(error.what())); }
        });
      }
      addIconAction(*design,Icon::Edit,"设计索引或约束",this,[this,id,node,isToken,relationship] {
        quesail::ui::Dialog dialog(this);
        dialog.setWindowTitle("Neo4j 图结构设计");
        dialog.resize(570,350);
        auto *layout=new QFormLayout(&dialog);
        auto *type=new quesail::ui::Select(&dialog);
        type->addItem("范围索引",int(D::RangeIndex));
        type->addItem("文本索引",int(D::TextIndex));
        type->addItem("唯一性约束",int(D::Unique));
        type->addItem("属性存在性约束",int(D::Exists));
        auto *entity=new quesail::ui::Select(&dialog);
        entity->addItems({"节点标签","关系类型"});
        entity->setCurrentIndex(relationship?1:0);
        entity->setEnabled(!isToken);
        auto *token=new QLineEdit(isToken?node.object:QString{},&dialog);
        token->setReadOnly(isToken);
        auto *name=new QLineEdit(&dialog);
        auto *fields=new QLineEdit(&dialog);
        fields->setPlaceholderText("属性名，以逗号分隔");
        auto *preview=new QPlainTextEdit(&dialog);
        preview->setReadOnly(true);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
        buttons->button(QDialogButtonBox::Ok)->setText("打开 Cypher 草稿");
        layout->addRow("操作",type);
        layout->addRow("对象类型",entity);
        layout->addRow("标签或关系类型",token);
        layout->addRow("名称",name);
        layout->addRow("属性",fields);
        layout->addRow("Cypher 预览",preview);
        layout->addRow(buttons);
        const auto update=[&] {
          try {
            auto properties=fields->text().split(',',Qt::SkipEmptyParts);
            for (auto& property : properties) property=property.trimmed();
            preview->setPlainText(quesail::neo4jSchemaDdl(D(type->currentData().toInt()),entity->currentIndex()==1,
                token->text(),name->text().trimmed(),properties));
            buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
          } catch (const std::exception& error) {
            preview->setPlainText(QString::fromUtf8(error.what()));
            buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
          }
        };
        connect(type,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,update);
        connect(entity,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,update);
        for (auto *field : {token,name,fields}) connect(field,&QLineEdit::textChanged,&dialog,update);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        update();
        if (dialog.exec()==QDialog::Accepted) newQuery(preview->toPlainText(),id,node.database);
      });
      break;
    }
    case A::EnableTrigger:
    case A::DisableTrigger: {
      const auto change = action==A::EnableTrigger ? quesail::CatalogObjectChange::EnableTrigger
                                                  : quesail::CatalogObjectChange::DisableTrigger;
      const QString toggleLabel = quesail::isExtendedObjectKind(kind)
          ? (action == A::EnableTrigger ? quesail::trText(QStringLiteral("启用%1"))
                                        : quesail::trText(QStringLiteral("禁用%1"))).arg(quesail::trText(quesail::catalogObjectTypeName(kind)))
          : quesail::trText(action == A::EnableTrigger ? QStringLiteral("启用触发器") : QStringLiteral("禁用触发器"));
      added=menu.addAction(toggleLabel,this,
                           [this,id,actionNode,change]{changeObject(id,actionNode,change);});
      bool supported = true;
      if (driver==quesail::DatabaseKind::CockroachDb && profile!=profiles_.cend()) {
        const auto version=QVersionNumber::fromString(quesail::cockroachVersionNumber(profile->serverVersion));
        supported=version.isNull() || version>=QVersionNumber(26,2);
        if (!supported) added->setToolTip(quesail::trText(QStringLiteral("CockroachDB 26.2 或更高版本支持触发器启停")));
      }
      added->setEnabled(idle && sourceWritable && supported);
      added=nullptr;
      break;
    }
    case A::TriggerFunction:
      added=menu.addAction("打开触发函数",this,[this,id,actionNode]{openTriggerFunction(id,actionNode);});break;
    case A::EditMaterializedViewSettings:
      added = menu.addAction("设置物化视图", this, [this, id, actionNode] { materializedViewSettingsDialog(id, actionNode); });
      added->setObjectName("contextMaterializedViewSettings");
      added->setEnabled(idle && sourceWritable);
      added = nullptr;
      break;
    case A::RefreshMaterializedView:
      added=menu.addAction("刷新物化视图数据",this,[this,id,actionNode]{changeObject(id,actionNode,quesail::CatalogObjectChange::RefreshMaterializedView);}); added->setObjectName("contextRefreshMaterializedView"); added->setEnabled(idle && sourceWritable); added=nullptr; break;
    case A::RefreshIndexStatistics:
      added=menu.addAction("刷新索引统计信息",this,[this,id,actionNode]{changeObject(id,actionNode,quesail::CatalogObjectChange::RefreshIndexStatistics);}); added->setObjectName("contextRefreshIndexStatistics"); added->setEnabled(idle && sourceWritable); added=nullptr; break;
    case A::CompileObject: {
      const auto label=driver==quesail::DatabaseKind::SQLServer ? quesail::trText(QStringLiteral("刷新并验证%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind))) :
        driver==quesail::DatabaseKind::Db2 ? (kind=="packageBody" ? quesail::trText(QStringLiteral("重新编译包体")) :
            quesail::isPackageObject(kind) || quesail::isPackageMember(node) ?
            quesail::trText(QStringLiteral("重新验证整个包")) : quesail::trText(QStringLiteral("重新验证%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind)))) :
        quesail::isPackageMember(node) ? quesail::trText(QStringLiteral("编译所属包体")) :
        (driver==quesail::DatabaseKind::IvorySql || driver==quesail::DatabaseKind::OpenGauss) ?
            (quesail::isPackageObject(kind) ? quesail::trText(QStringLiteral("验证%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind))) : quesail::trText(QStringLiteral("验证定义"))) :
        quesail::isPackageObject(kind) ? quesail::trText(QStringLiteral("编译%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind))) :
        driver==quesail::DatabaseKind::PolarDbPostgres ? quesail::trText(QStringLiteral("编译或验证定义")) :
        quesail::isInterSystems(driver) ? quesail::trText(QStringLiteral("编译所属类")) :
        (quesail::usesUpstreamPostgres(driver) || driver==quesail::DatabaseKind::YugabyteDb) ?
            quesail::trText(QStringLiteral("验证例程定义")) : quesail::trText(QStringLiteral("编译%1")).arg(quesail::trText(quesail::catalogObjectTypeName(kind)));
      added = menu.addAction(label, this,
        [this, id, actionNode] { changeObject(id, actionNode, quesail::CatalogObjectChange::Compile); });
      added->setObjectName("contextCompileObject");
      added->setEnabled(idle && sourceWritable);
      added = nullptr;
      break;
    }
    case A::BatchCompileInvalid: {
      if (kind == "connection") { added = addIconAction(menu, Icon::Compile, "全库编译", this, [this, id] { quesail::CatalogNode s; s.kind = QStringLiteral("connection"); openBatchCompile(id, s); }); added->setObjectName("contextFullDatabaseCompile"); added->setEnabled(idle); added = nullptr; break; }
      auto *compileMenu = addIconMenu(menu, Icon::Compile, "批量编译");
      compileMenu->setObjectName("contextBatchCompileMenu");
      compileMenu->setEnabled(idle && sourceWritable);

      const auto runFolderCompile = [this, id, node, actionNode](bool onlyInvalid) {
        if (service_.busy() || workspaceCloseFlow_)
          return;
        const auto target = databaseToolProfile(id, actionNode);
        if (!target)
          return;
        const QString dbName = actionNode.database;
        const QString schema = !actionNode.schema.isEmpty() ? actionNode.schema
                                                      : (actionNode.kind == "schema" ? actionNode.name : QString{});
        const QString scopeLabel = !schema.isEmpty() ? schema : (!dbName.isEmpty() ? dbName : target->name);
        const QString folderKind = actionNode.kind;
        status_->setText(quesail::trText(
            onlyInvalid ? QStringLiteral("正在检索 %1 下的无效对象")
                        : QStringLiteral("正在检索 %1 下的可编译对象")).arg(scopeLabel));
        const auto cancel = quesail::cancellation();
        runDatabaseJob(this, [profile = *target, dbName, schema, folderKind, onlyInvalid, cancel] {
          struct Outcome {
            int found = 0;
            quesail::BatchCompileObjectsResult compile;
          } outcome;
          auto db = quesail::connectDatabase(profile);
          const auto list = quesail::loadCompilableObjects(
              *db, profile, dbName, schema, folderKind, onlyInvalid, false, cancel);
          if (list.cancelled || (cancel && cancel->load())) {
            outcome.compile.cancelled = true;
            return outcome;
          }
          if (!list.error.isEmpty())
            throw std::runtime_error(list.error.toStdString());
          QVector<quesail::CatalogNode> targets;
          targets.reserve(list.objects.size());
          for (const auto &entry : list.objects)
            targets.push_back(entry.node);
          outcome.found = targets.size();
          if (!targets.isEmpty()) {
            db.reset();
            outcome.compile = quesail::compileCatalogObjects(profile, targets, cancel);
          }
          return outcome;
        }, [this, id, node, folderKind, onlyInvalid, scopeLabel](const auto &outcomeOpt, const QString &error) {
          if (!error.isEmpty()) {
            status_->setText(QStringLiteral("批量编译失败"));
            showError(QStringLiteral("批量编译失败"), error);
            return;
          }
          if (!outcomeOpt)
            return;
          if (outcomeOpt->found == 0) {
            status_->setText(quesail::trText(
                onlyInvalid ? QStringLiteral("%1 下没有需要编译的无效对象")
                            : QStringLiteral("%1 下没有可编译对象")).arg(scopeLabel));
            quesail::ui::MessageDialog::information(
                this, QStringLiteral("批量编译完成"),
                quesail::trText(onlyInvalid ? QStringLiteral("%1 下当前没有无效对象。")
                                            : QStringLiteral("%1 下当前没有可编译对象。"))
                    .arg(scopeLabel));
            return;
          }
          if (navigation_) {
            if (folderKind == QLatin1String("schema") || folderKind == QLatin1String("database")) {
              for (const char *fk : {"views", "materializedViews", "functions", "procedures", "triggers", "packages"})
                navigation_->refreshFolder(id, node, QString::fromLatin1(fk), true);
            } else {
              navigation_->refreshFolder(id, node, folderKind);
            }
          }
          const auto &res = outcomeOpt->compile;
          status_->setText(quesail::trText(QStringLiteral("批量编译 %1：共 %2 个，成功 %3 个，失败 %4 个"))
                               .arg(scopeLabel).arg(res.attempted).arg(res.succeeded).arg(res.failed));
          QStringList failLines;
          for (const auto &item : res.items) {
            if (!item.attempted || item.succeeded)
              continue;
            const QString msg = !item.error.isEmpty() ? item.error : item.diagnostics;
            failLines << QStringLiteral("%1: %2").arg(item.node.name, msg);
            if (failLines.size() >= 12)
              break;
          }
          if (res.cancelled) {
            status_->setText(quesail::trText(QStringLiteral("批量编译已停止：成功 %1 个，失败 %2 个"))
                                 .arg(res.succeeded).arg(res.failed));
          } else if (res.failed == 0) {
            quesail::ui::MessageDialog::information(
                this, QStringLiteral("批量编译完成"),
                quesail::trText(QStringLiteral("已在 %1 中编译 %2 个对象，全部成功。"))
                    .arg(scopeLabel).arg(res.succeeded));
          } else {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("批量编译完成（部分失败）"),
                quesail::trText(QStringLiteral("共尝试 %1 个，成功 %2 个，失败 %3 个：\n%4"))
                    .arg(res.attempted).arg(res.succeeded).arg(res.failed)
                    .arg(failLines.join(QLatin1Char('\n'))));
          }
        });
      };

      auto *invalidAct = addIconAction(*compileMenu, Icon::Compile, "编译无效对象", this, [runFolderCompile] { runFolderCompile(true); });
      invalidAct->setObjectName("contextBatchCompileInvalid"); invalidAct->setEnabled(idle && sourceWritable);
      auto *allAct = addIconAction(*compileMenu, Icon::Compile, "编译全部对象", this, [runFolderCompile] { runFolderCompile(false); });
      allAct->setObjectName("contextBatchCompileAll"); allAct->setEnabled(idle && sourceWritable);
      compileMenu->addSeparator();
      auto *openToolAct = addIconAction(*compileMenu, Icon::Compile, "打开批量编译工具", this, [this, id, actionNode] { openBatchCompile(id, actionNode); });
      openToolAct->setObjectName("contextOpenBatchCompileTool"); openToolAct->setEnabled(idle);

      added = nullptr;
      break;
    }
    case A::RenameObject:
      if (node.kind == "column") {
        added = menu.addAction("重命名字段", this, [this, item] { editTableChild(item, 5); });
        added->setObjectName("contextRenameColumn");
        added->setToolTip("在表设计器中编辑字段名");
      } else {
        added = menu.addAction("重命名", this,
          [this, id, actionNode] { changeObject(id,actionNode,quesail::CatalogObjectChange::Rename); });
        added->setObjectName("contextRenameObject");
      }
      added->setEnabled(idle && sourceWritable && (node.kind != "column" || relationKind(item) == "table"));
      added = nullptr;
      break;
    case A::ObjectProperties:
      added = menu.addAction(quesail::isCqlFamily(driver) && (kind == "table" || kind == "view")
                                 ? "属性 / CQL 定义" : "属性",
                             this, [this, id, actionNode] { showObjectProperties(id, actionNode); });
      added->setObjectName("contextObjectProperties");
      break;
    case A::ViewDependencies:
      added = menu.addAction("查看依赖关系", this,
                             [this, id, actionNode] { showObjectProperties(id, actionNode, "dependencies"); });
      added->setObjectName("contextViewDependencies");
      added->setEnabled(idle);
      break;
    case A::ViewDependents:
      added = menu.addAction("查看被依赖关系", this,
                             [this, id, actionNode] { showObjectProperties(id, actionNode, "dependents"); });
      added->setObjectName("contextViewDependents");
      added->setEnabled(idle);
      break;
    case A::DebugSource:
    case A::CallSource: {
      if (driver==quesail::DatabaseKind::PrestoSql && kind=="builtin") {
        added=menu.addAction("生成调用 SQL",this,[this,id,node,actionNode] {
          newQuery(node.tableProperties.value("invocationSql").toString(),id,actionNode.database,quesail::WorkspaceTabKind::Query,actionNode.schema);
        });
        added->setEnabled(idle);
        break;
      }
      const bool traceCall = action==A::DebugSource &&
          (driver==quesail::DatabaseKind::CockroachDb || driver==quesail::DatabaseKind::SunDb ||
           (quesail::isGenericJdbc(driver) && quesail::genericJdbcPostgresObject(node)));
      const bool directCall = quesail::usesTypedPgwireValues(driver) || driver==quesail::DatabaseKind::SQLServer ||
          driver==quesail::DatabaseKind::Db2 || driver==quesail::DatabaseKind::SunDb ||
          quesail::supportsNativeMySqlRoutineCall(driver) || quesail::usesSchemaOnlyJdbc(driver) ||
          (quesail::isGenericJdbc(driver) && quesail::genericJdbcPostgresObject(node));
      added = menu.addAction(action==A::DebugSource ? (traceCall ? "跟踪例程调用" : "调试例程") :
          directCall ? "调用例程" : "生成调用 SQL",
          this, [this, item, action, traceCall] {
        const auto invoke=[this,action,traceCall](SourcePane* pane) {
            if(action==A::DebugSource && !traceCall)emit pane->debugRequested();
            else callSource(pane,traceCall);
        };
        openSource(item, true);
        auto *p = dynamic_cast<SourcePane *>(tabs_->currentWidget());
        if (!p)
          return;
        if (p->loaded) {
          invoke(p);
        }
        else {
          auto id = p->requestId;
          auto connection = std::make_shared<QMetaObject::Connection>();
          *connection = connect(
              &service_, &quesail::QueryService::sourceDesignCompleted, p,
              [p, id, invoke, connection](const QString &done,
                           const quesail::SourceDesignResult &result) {
                if (done != id)
                  return;
                disconnect(*connection);
                if (result.error.isEmpty() && !result.cancelled)
                  QTimer::singleShot(0, p, [p, invoke] { invoke(p); });
              });
        }
      });
      added->setEnabled(idle && ((action == A::DebugSource && !traceCall) || !directCall || sourceWritable));
      break;
    }
    case A::Definition:
      added = menu.addAction("查看定义 / 结构", this,
                             [this, item] { openObject(item, true); });
      break;
    case A::MongoCreateCollection:
    case A::MongoInsertDocument:
    case A::MongoCreateIndex:
    case A::MongoEditIndex:
    case A::MongoDropIndex:
    case A::MongoDropCollection: {
      const bool create = action == A::MongoCreateCollection;
      const bool insert = action == A::MongoInsertDocument;
      const bool index = action == A::MongoCreateIndex;
      const bool editIndex = action == A::MongoEditIndex;
      const bool dropIndex = action == A::MongoDropIndex;
      if (((editIndex || dropIndex) && (node.name=="_id_" || node.tableProperties.value("mongoPrimaryIndex").toBool())) ||
          ((insert || index) && node.detail == "view")) break;
      const auto text = create ? "新建集合命令" : insert ? "插入文档命令" :
          index ? "新建索引命令" : editIndex ? "编辑索引选项…" : dropIndex ? "删除索引命令" : "删除集合命令";
      const auto command = create ? "create" : insert ? "insert" :
          index ? "createIndexes" : editIndex ? "collMod" : dropIndex ? "dropIndexes" : "drop";
      QJsonObject options;
      if (editIndex) {
        const auto ttl=node.tableProperties.value("mongoIndexTtl");
        if (ttl.isValid()) options["expireAfterSeconds"]=QJsonValue::fromVariant(ttl);
        if (node.tableProperties.value("mongoIndexHidden").toBool()) options["hidden"]=true;
      }
      const auto draft = quesail::mongoCommandDraft(command, create ? QString("new_collection") : node.object, node.name, options);
      auto *entry = menu.addAction(text, this, [this, draft, id, actionNode, editIndex] {
        newQuery(draft, id, actionNode.database, quesail::WorkspaceTabKind::Query, actionNode.schema);
        status_->setText(editIndex ? "可在 index 中修改 hidden 或 expireAfterSeconds，支持范围取决于服务端版本"
                                  : "已打开 MongoDB 命令草稿，可编辑后执行");
      });
      entry->setEnabled(idle && !readOnly);
      break;
    }
    case A::TableViews: {
      auto *views = menu.addMenu("通过配置文件打开表");
      views->setEnabled(idle);
      auto profiles = tableSettings_.value(NavigationPane::tableSettingsKey(id, node))
                          .toObject()
                          .value("profiles")
                          .toObject()
                          .value(node.object)
                          .toArray();
      for (auto value : profiles) {
        auto view = value.toObject();
        addIconAction(*views, Icon::Filter, view["name"].toString(), this,
                         [this, item, view] { openTableView(item, view); });
      }
      if (!profiles.isEmpty())
        views->addSeparator();
      addIconAction(*views, Icon::Tables, "默认配置", this,
                       [this, item] { openObject(item, false); });
      if (!profiles.isEmpty()) {
        auto *remove = addIconMenu(*views, Icon::Remove, "删除配置");
        for (auto value : profiles) {
          auto name = value.toObject()["name"].toString();
          addIconAction(*remove, Icon::Remove, name, this, [this, id, node, name] {
            auto key = NavigationPane::tableSettingsKey(id, node);
            auto before = tableSettings_;
            auto settings = tableSettings_[key].toObject();
            auto all = settings["profiles"].toObject();
            QJsonArray remaining;
            for (auto value : all[node.object].toArray())
              if (value.toObject()["name"].toString() != name)
                remaining << value;
            all[node.object] = remaining;
            settings["profiles"] = all;
            tableSettings_[key] = settings;
            if (!saveTableSettings(tableSettings_))
              tableSettings_ = before;
          });
        }
      }
      auto *saveView = addIconAction(*views, Icon::Save, "保存当前筛选为配置", this,
                                        [this, item] { saveTableView(item); });
      auto *pane = dynamic_cast<DataPane *>(tabs_->currentWidget());
      saveView->setEnabled(pane && pane->isLoaded() && pane->matchesTable(id, node));
      break;
    }
    case A::TablePermissions:
      if (quesail::supportsTableAction(driver,
                                       quesail::TableAction::GrantPrivileges)) {
        added = menu.addAction("设置权限", this, [this, item] {
          tableTaskDialog(item, quesail::TableAction::GrantPrivileges);
        });
        added->setEnabled(idle && !readOnly);
        added = nullptr;
      }
      break;
    case A::GenerateTableData:
      if (quesail::supportsUnifiedDataGeneration(driver) ||
          quesail::supportsTableAction(driver, quesail::TableAction::GenerateData)) {
        added = menu.addAction("数据生成", this, [this, id, actionNode] {
          auto target = actionNode; if (target.object.isEmpty() && (target.kind == QLatin1String("table") || target.kind == QLatin1String("mongoCollection") || target.kind == QLatin1String("searchIndex"))) target.object = target.name; openDataGenerator(id, target);
        });
        added->setEnabled(idle);
        added = nullptr;
      }
      break;
    case A::TableModel: {
      if (refreshSearch) {
        added = menu.addAction("逆向到 ER 图", this, [this, id, actionNode] {
          QTimer::singleShot(0, this, [this, id, actionNode] { importErProject(id, actionNode); });
        });
        break;
      }
      const QPersistentModelIndex index(navigation_->indexFor(item));
      added = menu.addAction("逆向到 ER 图", this, [this, index] {
        QTimer::singleShot(0, this, [this, index] {
          if (index.isValid())
            importErProject(navigation_->itemFor(index));
        });
      });
      break;
    }
    case A::TableBI:
      added = menu.addAction("创建 BI 工作区", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::BuildBI);
      });
      break;
    case A::ShareTable:
      added = menu.addAction("共享结构文档", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::Dictionary);
      });
      break;
    case A::FastOpen:
      added = menu.addAction("打开表（快速）", this, [this, item] {
        auto n = quesail::ui::resolveCatalogNodeFromTreeItem(item);
        auto id = quesail::ui::resolveProfileIdFromTreeItem(item);
        for (const auto &p : profiles_)
          if (p.id == id) {
            newQuery(quesail::previewSql(p, n), id, n.database,
                     quesail::WorkspaceTabKind::Preview, n.schema);
            tabs_->setTabText(tabs_->currentIndex(), quesail::trText(QStringLiteral("%1 · 快速")).arg(n.object));
            runCurrent();
            break;
          }
      });
      break;
    case A::RenameTable:
      added = menu.addAction("重命名", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::Rename);
      });
      added->setEnabled(idle && !readOnly);
      added = nullptr;
      break;
    case A::DropTable:
      added = menu.addAction("删除表", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::Drop);
      });
      added->setEnabled(idle && !readOnly);
      added = nullptr;
      break;
    case A::DeleteRows:
      if (!quesail::supportsBulkTables(driver, kind)) {
        added = menu.addAction("清空表", this, [this, item] { tableTaskDialog(item, quesail::TableAction::DeleteRows); });
        added->setEnabled(idle && !readOnly); added = nullptr; break;
      }
      [[fallthrough]];
    case A::ClearAllTables:
    case A::DropAllTables: {
      const bool drop=action==A::DropAllTables;
      const auto title=quesail::isRedisFamily(driver) ? QString("清空当前库的键")
          : quesail::isMongoFamily(driver) ? (drop ? QString("删除所有集合")
                : kind=="mongoCollection" ? QString("清空集合") : QString("清空所有集合数据"))
          : drop ? QString("删除所有表") : kind=="table" || kind=="cassandraTable"
                ? QString("清空表") : QString("清空所有表数据");
      added=menu.addAction(title,this,[this,id,actionNode,drop] {
          QTimer::singleShot(0,this,[this,id,actionNode,drop] {bulkTableDialog(id,actionNode,drop);});
      });
      added->setObjectName(drop ? "contextDropAllTables" : "contextClearAllTables");
      added->setEnabled(idle && !readOnly && !bulkTableBusy_);
      break;
    }
    case A::TruncateTable:
      added = menu.addAction("截断表", this, [this, item, id, actionNode, driver, kind] {
        if (quesail::supportsBulkTables(driver, kind) && quesail::supportsBulkTruncate(driver)) bulkTableDialog(id, actionNode, false, true);
        else tableTaskDialog(item, quesail::TableAction::Truncate);
      });
      added->setEnabled(idle && !readOnly && !bulkTableBusy_); added = nullptr; break;
    case A::CopyTable: {
      if (!quesail::supportsTableAction(driver, quesail::TableAction::CopyData))
        break;
      auto *copy = menu.addMenu("复制表");
      copy->setEnabled(idle && !readOnly);
      addIconAction(*copy, Icon::Tables, "结构和数据", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::CopyData);
      });
      addIconAction(*copy, Icon::Document, "仅结构", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::CopyStructure);
      });
      break;
    }
    case A::ImportTable:
      added = menu.addAction("导入向导", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::ImportCsv);
      });
      added->setEnabled(idle && !readOnly);
      added = nullptr;
      break;
    case A::ExportTable:
      added = menu.addAction("导出向导", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::ExportCsv);
      });
      break;
    case A::Dictionary:
      added = menu.addAction("数据字典", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::Dictionary);
      });
      break;
    case A::DumpTable: {
      if (!quesail::supportsTableAction(driver,
                                        quesail::TableAction::ExportSql))
        break;
      auto *dump = menu.addMenu("转储 SQL 文件");
      dump->setEnabled(idle);
      addIconAction(*dump, Icon::Tables, "结构和数据", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::ExportSql, {}, true);
      });
      addIconAction(*dump, Icon::Document, "仅结构", this, [this, item] {
        tableTaskDialog(item, quesail::TableAction::ExportSql, {}, false);
      });
      break;
    }
    case A::MaintainTable: {
      auto *maintain = menu.addMenu("维护");
      using T = quesail::TableAction;
      auto taskAction = [&](QMenu *m, const QString &title, T a,
                            const QString &option = QString{}) {
        const auto icon = a == T::Repair ? Icon::Repair : a == T::Check ? Icon::Check
            : a == T::CountRows ? Icon::Tables : Icon::Bi;
        auto *action = addIconAction(*m, icon, title, this, [this, item, a, option] {
          tableTaskDialog(item, a, option);
        });
        action->setEnabled(idle &&
                           (!readOnly || !quesail::tableActionWrites(a)));
      };
      if (quesail::supportsTableAction(driver, T::Analyze)) taskAction(maintain, "分析表", T::Analyze);
      if (quesail::supportsTableAction(driver, T::Check)) {
        if (quesail::isMySqlFamily(driver) && driver != quesail::DatabaseKind::TiDB) {
          auto *checks = addIconMenu(*maintain, Icon::Check, "检查表");
          for (auto pair :
               {qMakePair(QString("常规"), QString{}),
                qMakePair(QString("快速（Quick）"), QString("QUICK")),
                qMakePair(QString("快（Fast）"), QString("FAST")),
                qMakePair(QString("已更改"), QString("CHANGED")),
                qMakePair(QString("扩展"), QString("EXTENDED"))})
            taskAction(checks, pair.first, T::Check, pair.second);
        } else
          taskAction(maintain, driver == quesail::DatabaseKind::ScyllaDb ? "检查表目录" : "检查表", T::Check);
      }
      if (quesail::supportsTableAction(driver, T::Optimize))
        taskAction(maintain,
                   driver == quesail::DatabaseKind::SQLite ? "整理数据库文件"
                                                           : "优化表",
                   T::Optimize);
      if (quesail::supportsTableAction(driver, T::Repair)) {
        auto *repairs = addIconMenu(*maintain, Icon::Repair, "修复表");
        taskAction(repairs, "快速（Quick）", T::Repair, "QUICK");
        taskAction(repairs, "扩展", T::Repair, "EXTENDED");
      }
      if (quesail::supportsTableAction(driver, T::CountRows)) taskAction(maintain, "获取行的总数", T::CountRows);
      if (maintain->isEmpty()) { menu.removeAction(maintain->menuAction()); delete maintain; }
      break;
    }
    case A::CopyTableReference:
      menu.addAction("复制", this, [this, actionNode, id] {
        auto *mime = new QMimeData;
        QJsonObject reference{{"profile", id},
                              {"database", actionNode.database},
                              {"schema", actionNode.schema},
                              {"table", actionNode.object}};
        mime->setData("application/x-quesail-table",
                      QJsonDocument(reference).toJson(QJsonDocument::Compact));
        mime->setText(actionNode.object);
        QApplication::clipboard()->setMimeData(mime);
      });
      break;
    case A::PasteTable: {
      auto *mime = QApplication::clipboard()->mimeData();
      auto reference = mime ? QJsonDocument::fromJson(
                                  mime->data("application/x-quesail-table"))
                                  .object()
                            : QJsonObject{};
      auto *paste =
          menu.addAction("粘贴", this, [this, item] { pasteTable(item); });
      paste->setEnabled(
          idle && !readOnly && reference["profile"].toString() == id &&
          reference["database"].toString() == actionNode.database &&
          reference["schema"].toString() == actionNode.schema &&
          quesail::supportsTableAction(driver, quesail::TableAction::CopyData));
      break;
    }
    }
    if (added)
      added->setEnabled(idle);
    const auto entries = menu.actions();
    for (; decoratedCount < entries.size(); ++decoratedCount)
      if (!entries[decoratedCount]->isSeparator() && entries[decoratedCount]->icon().isNull())
        quesail::ui::setActionIcon(entries[decoratedCount], nodeActionIcon(action, node.kind));
  }
  if (driver == quesail::DatabaseKind::DuckDb && profile != profiles_.cend()) appendDuckDbContextMenuActions(menu, this, *profile, actionNode, idle, readOnly, navigation_->connectionOpen(id), [this, id](const QString &sql, const QString &db, const QString &schema) { newQuery(sql, id, db, quesail::WorkspaceTabKind::Query, schema); if (auto *p = qobject_cast<QueryPane *>(tabs_->currentWidget())) QTimer::singleShot(0, p, [p] { emit p->runRequested(); }); }, [this, id, refreshSearch] { if (refreshSearch) refreshSearch(); navigation_->queueRefresh(id); }); if (profile != profiles_.cend()) quesail::ui::attachExtendedDbaNodeActions(&menu, *profile, actionNode.kind, actionNode.object.isEmpty() ? actionNode.name : actionNode.object, actionNode.schema, this, [this, id, actionNode](const QString &, const QString &sql) { newQuery(sql, id, actionNode.database, quesail::WorkspaceTabKind::Query, actionNode.schema); });
}
