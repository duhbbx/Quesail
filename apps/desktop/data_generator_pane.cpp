#include "data_generator_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quick_action_icons.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/generation_configuration.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/search_index.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMetaObject>
#include <QPointer>
#include <QProgressBar>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

using quesail::trText;

namespace {

QString generatorScopeLabel(const quesail::CatalogNode &node) {
    if (!node.schema.isEmpty() && !node.database.isEmpty() && node.database != node.schema)
        return node.database + QStringLiteral(" / ") + node.schema;
    if (!node.schema.isEmpty())
        return node.schema;
    if (!node.database.isEmpty())
        return node.database;
    return node.name;
}

QString relationalObjectLabel(const quesail::CatalogNode &node, const quesail::CatalogNode &scope) {
    if (!node.schema.isEmpty() && scope.kind != QLatin1String("schema") &&
        node.schema != QLatin1String("main")) {
        return node.schema + QLatin1Char('.') + node.object;
    }
    return node.object;
}

QString docRuleLabelForKey(const QString &key) {
    const auto keys = quesail::documentGenerationRuleKeys();
    const auto labels = quesail::documentGenerationRuleLabels();
    const int idx = keys.indexOf(key);
    return (idx >= 0 && idx < labels.size()) ? quesail::trText(labels.at(idx)) : quesail::trText(QStringLiteral("文本加序号"));
}

QString relRuleLabelForKey(const QString &key) {
    const auto keys = quesail::generationRuleKeys();
    const auto labels = quesail::generationRuleLabels();
    const int idx = keys.indexOf(key);
    if (idx >= 0 && idx < labels.size())
        return quesail::trText(labels.at(idx));
    return quesail::trText(QStringLiteral("数据库默认值"));
}

QVector<quesail::CatalogNode> collectRelationalTables(quesail::Database &db,
                                                      const quesail::ConnectionProfile &profile,
                                                      const quesail::CatalogNode &scopeNode,
                                                      const quesail::Cancellation &cancel) {
    QVector<quesail::CatalogNode> out;
    const auto top = quesail::loadCatalog(db, profile, scopeNode, cancel);
    if ((cancel && cancel->load()) || !top.error.isEmpty())
        return out;

    auto readFolder = [&](const quesail::CatalogNode &folder) {
        const auto res = quesail::loadCatalog(db, profile, folder, cancel);
        if (cancel && cancel->load()) return;
        for (const auto &n : res.nodes) {
            if (n.kind == QLatin1String("table"))
                out.append(n);
        }
    };

    bool hadFolder = false;
    QVector<quesail::CatalogNode> schemas;
    for (const auto &n : top.nodes) {
        if (n.kind == QLatin1String("tables")) {
            hadFolder = true;
            readFolder(n);
        } else if (n.kind == QLatin1String("table")) {
            out.append(n);
        } else if (n.kind == QLatin1String("schema") && !quesail::isSystemCatalogNode(profile.driver, n)) {
            schemas.append(n);
        }
    }
    if (!hadFolder) {
        for (const auto &s : schemas) {
            if (cancel && cancel->load()) break;
            const auto children = quesail::loadCatalog(db, profile, s, cancel);
            for (const auto &c : children.nodes) {
                if (c.kind == QLatin1String("tables")) readFolder(c);
                else if (c.kind == QLatin1String("table")) out.append(c);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        const int s = a.schema.compare(b.schema, Qt::CaseInsensitive);
        return s != 0 ? s < 0 : a.object.compare(b.object, Qt::CaseInsensitive) < 0;
    });
    return out;
}

quesail::TableDefinition buildSyntheticRelationalTable(const QString &tableName,
                                                       const QVector<quesail::DocumentFieldSpec> &fields) {
    quesail::TableDefinition def;
    def.node.object = tableName.trimmed().isEmpty() ? QStringLiteral("sample_table") : tableName.trimmed();
    for (const auto &f : fields) {
        quesail::TableColumn col;
        col.name = f.name;
        col.type = f.fieldType.isEmpty() ? QStringLiteral("VARCHAR(120)") : f.fieldType;
        col.nullable = true;
        def.columns.push_back(col);
    }
    return def;
}

quesail::QueryResult documentsToQueryResult(const QVector<quesail::DocumentFieldSpec> &fields,
                                            const QVector<QJsonObject> &docs) {
    quesail::QueryResult res;
    for (const auto &f : fields) {
        res.columns << f.name;
        res.columnTypes << (f.fieldType.isEmpty() ? QStringLiteral("TEXT") : f.fieldType);
    }
    for (const auto &doc : docs) {
        QVector<QVariant> row;
        row.reserve(fields.size());
        for (const auto &f : fields) {
            const auto val = doc.value(f.name);
            if (val.isNull() || val.isUndefined())
                row.push_back(QVariant());
            else if (val.isBool())
                row.push_back(val.toBool());
            else if (val.isDouble())
                row.push_back(val.toVariant());
            else if (val.isArray() || val.isObject())
                row.push_back(QString::fromUtf8(QJsonDocument::fromVariant(val.toVariant()).toJson(QJsonDocument::Compact)));
            else
                row.push_back(val.toString());
        }
        res.rows.push_back(std::move(row));
    }
    return res;
}

} // namespace

DataGeneratorPane::DataGeneratorPane(const QVector<quesail::ConnectionProfile> *profiles,
                                     AuthenticateFn authenticate,
                                     quesail::QueryService &service,
                                     QString dataDirectory,
                                     OpenQueryFn openQueryDraft,
                                     OpenRestFn openRestConsole,
                                     OnMutatedFn onMutated,
                                     QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      authenticate_(std::move(authenticate)),
      service_(service),
      dataDirectory_(std::move(dataDirectory)),
      openQueryDraft_(std::move(openQueryDraft)),
      openRestConsole_(std::move(openRestConsole)),
      onMutated_(std::move(onMutated)) {
    Q_UNUSED(service_);
    setObjectName(QStringLiteral("dataGeneratorPane"));
    cancel_ = quesail::cancellation();
    buildUi();
    applyThemeStyles();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    refreshConnections();
}

DataGeneratorPane::~DataGeneratorPane() {
    if (cancel_)
        cancel_->store(true);
    const auto workers = activeWorkers_;
    for (QThread *t : workers) {
        if (t && t->isRunning())
            t->wait(5000);
    }
}

void DataGeneratorPane::buildUi() {
    using namespace quesail::ui;
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // 1. Target selector card
    topCard_ = new QFrame(this);
    styleCardPanel(topCard_);
    auto *topLayout = new QHBoxLayout(topCard_);
    topLayout->setContentsMargins(12, 10, 12, 10);
    topLayout->setSpacing(8);

    auto *connLbl = new QLabel(trText(QStringLiteral("连接")), topCard_);
    connectionSelect_ = new Select(topCard_);
    connectionSelect_->setObjectName(QStringLiteral("dgConnectionSelect"));
    connectionSelect_->setMinimumWidth(180);

    engineBadge_ = makeBadgeLabel(trText(QStringLiteral("多引擎数据生成")), QStringLiteral("info"), topCard_);
    engineBadge_->setObjectName(QStringLiteral("dgEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);

    scopeLabel_ = new QLabel(trText(QStringLiteral("数据库")), topCard_);
    scopeSelect_ = new Select(topCard_);
    scopeSelect_->setObjectName(QStringLiteral("dgScopeSelect"));
    scopeSelect_->setMinimumWidth(150);

    objectLabel_ = new QLabel(trText(QStringLiteral("目标对象")), topCard_);
    objectLabel_->setProperty("i18nSkip", true);
    objectSelect_ = new Select(topCard_);
    objectSelect_->setObjectName(QStringLiteral("dgObjectSelect"));
    objectSelect_->setEditable(true);
    objectSelect_->setMinimumWidth(200);
    if (auto *edit = objectSelect_->lineEdit()) {
        edit->setPlaceholderText(trText(QStringLiteral("可留空或直接输入名称")));
        edit->setClearButtonEnabled(true);
    }

    loadSchemaBtn_ = new Button(QStringLiteral("读取结构"), QStringLiteral("dgLoadSchemaBtn"), QuickActionIcon::Refresh, topCard_);

    topLayout->addWidget(connLbl);
    topLayout->addWidget(connectionSelect_, 2);
    topLayout->addWidget(engineBadge_);
    topLayout->addWidget(scopeLabel_);
    topLayout->addWidget(scopeSelect_, 1);
    topLayout->addWidget(objectLabel_);
    topLayout->addWidget(objectSelect_, 2);
    topLayout->addWidget(loadSchemaBtn_);
    root->addWidget(topCard_);

    // 2. Engine-specific configuration stack
    configCard_ = new QFrame(this);
    styleCardPanel(configCard_);
    auto *configOuter = new QVBoxLayout(configCard_);
    configOuter->setContentsMargins(12, 8, 12, 8);
    configOuter->setSpacing(4);
    configStack_ = new QStackedWidget(configCard_);
    configStack_->setObjectName(QStringLiteral("dgConfigStack"));

    // Page 0: Relational
    auto *relPage = new QWidget(configStack_);
    relPage->setObjectName(QStringLiteral("dgRelationalConfig"));
    auto *relGrid = new QGridLayout(relPage);
    relGrid->setContentsMargins(0, 0, 0, 0);
    relGrid->setHorizontalSpacing(12);
    relGrid->setVerticalSpacing(6);
    relSizeMode_ = new Select(relPage);
    relSizeMode_->setObjectName(QStringLiteral("dgRelSizeMode"));
    relSizeMode_->addItem(trText(QStringLiteral("按行数")), QStringLiteral("rows"));
    relSizeMode_->addItem(trText(QStringLiteral("按估算容量")), QStringLiteral("capacity"));
    relSizeInput_ = new TextInput(QStringLiteral("100"), relPage);
    relSizeInput_->setObjectName(QStringLiteral("dgRelSizeInput"));
    relSizeInput_->setMaxLength(40);
    relSeedInput_ = new TextInput(QStringLiteral("1"), relPage);
    relSeedInput_->setObjectName(QStringLiteral("dgRelSeedInput"));
    relSeedInput_->setMaxLength(20);
    relOutputMode_ = new Select(relPage);
    relOutputMode_->setObjectName(QStringLiteral("dgRelOutputMode"));
    relOutputMode_->addItem(trText(QStringLiteral("直接写入目标表")), QStringLiteral("direct"));
    relOutputMode_->addItem(trText(QStringLiteral("仅生成 INSERT SQL 脚本")), QStringLiteral("script"));
    relGrid->addWidget(new QLabel(trText(QStringLiteral("生成规模")), relPage), 0, 0);
    relGrid->addWidget(relSizeMode_, 0, 1);
    relGrid->addWidget(relSizeInput_, 0, 2);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("随机种子")), relPage), 0, 3);
    relGrid->addWidget(relSeedInput_, 0, 4);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("输出方式")), relPage), 0, 5);
    relGrid->addWidget(relOutputMode_, 0, 6);
    relGrid->setColumnStretch(2, 1);
    relGrid->setColumnStretch(6, 1);
    configStack_->addWidget(relPage);

    // Page 1: Elasticsearch / OpenSearch
    auto *esPage = new QWidget(configStack_);
    esPage->setObjectName(QStringLiteral("dgElasticsearchConfig"));
    auto *esGrid = new QGridLayout(esPage);
    esGrid->setContentsMargins(0, 0, 0, 0);
    esGrid->setHorizontalSpacing(10);
    esGrid->setVerticalSpacing(6);
    esCountInput_ = new TextInput(QStringLiteral("100"), esPage);
    esCountInput_->setObjectName(QStringLiteral("dgEsCount"));
    esSeedInput_ = new TextInput(QStringLiteral("1"), esPage);
    esSeedInput_->setObjectName(QStringLiteral("dgEsSeed"));
    esBatchInput_ = new TextInput(QStringLiteral("500"), esPage);
    esBatchInput_->setObjectName(QStringLiteral("dgEsBatchSize"));
    esIdStrategy_ = new Select(esPage);
    esIdStrategy_->setObjectName(QStringLiteral("dgEsIdStrategy"));
    esIdStrategy_->addItem(trText(QStringLiteral("服务端自动生成")), int(quesail::DocumentIdStrategy::ServerAuto));
    esIdStrategy_->addItem(trText(QStringLiteral("UUID v4")), int(quesail::DocumentIdStrategy::UuidV4));
    esIdStrategy_->addItem(trText(QStringLiteral("ULID 有序标识")), int(quesail::DocumentIdStrategy::Ulid));
    esIdStrategy_->addItem(trText(QStringLiteral("顺序前缀 ID")), int(quesail::DocumentIdStrategy::SequentialPrefix));
    esIdPrefix_ = new TextInput(QStringLiteral("doc_"), esPage);
    esIdPrefix_->setObjectName(QStringLiteral("dgEsIdPrefix"));
    esRefreshPolicy_ = new Select(esPage);
    esRefreshPolicy_->setObjectName(QStringLiteral("dgEsRefresh"));
    esRefreshPolicy_->addItem(trText(QStringLiteral("wait_for (立即检索可见)")), QStringLiteral("wait_for"));
    esRefreshPolicy_->addItem(trText(QStringLiteral("true (强制刷新)")), QStringLiteral("true"));
    esRefreshPolicy_->addItem(trText(QStringLiteral("false (异步后台刷新)")), QStringLiteral("false"));
    esRoutingField_ = new TextInput(esPage);
    esRoutingField_->setObjectName(QStringLiteral("dgEsRouting"));
    esRoutingField_->setPlaceholderText(trText(QStringLiteral("可选：作为 routing 的字段名")));
    esOutputMode_ = new Select(esPage);
    esOutputMode_->setObjectName(QStringLiteral("dgEsOutputMode"));
    esOutputMode_->addItem(trText(QStringLiteral("直接 Bulk 写入索引")), QStringLiteral("direct"));
    esOutputMode_->addItem(trText(QStringLiteral("仅生成 Bulk NDJSON 脚本")), QStringLiteral("script"));

    esGrid->addWidget(new QLabel(trText(QStringLiteral("文档数量")), esPage), 0, 0);
    esGrid->addWidget(esCountInput_, 0, 1);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("Bulk 批次")), esPage), 0, 2);
    esGrid->addWidget(esBatchInput_, 0, 3);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("随机种子")), esPage), 0, 4);
    esGrid->addWidget(esSeedInput_, 0, 5);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("Refresh 策略")), esPage), 0, 6);
    esGrid->addWidget(esRefreshPolicy_, 0, 7);

    esGrid->addWidget(new QLabel(trText(QStringLiteral("_id 策略")), esPage), 1, 0);
    esGrid->addWidget(esIdStrategy_, 1, 1);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("ID 前缀")), esPage), 1, 2);
    esGrid->addWidget(esIdPrefix_, 1, 3);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("Routing 字段")), esPage), 1, 4);
    esGrid->addWidget(esRoutingField_, 1, 5);
    esGrid->addWidget(new QLabel(trText(QStringLiteral("输出方式")), esPage), 1, 6);
    esGrid->addWidget(esOutputMode_, 1, 7);
    for (int col : {1, 3, 5, 7}) esGrid->setColumnStretch(col, 1);
    configStack_->addWidget(esPage);

    // Page 2: MongoDB
    auto *mongoPage = new QWidget(configStack_);
    mongoPage->setObjectName(QStringLiteral("dgMongoConfig"));
    auto *mongoGrid = new QGridLayout(mongoPage);
    mongoGrid->setContentsMargins(0, 0, 0, 0);
    mongoGrid->setHorizontalSpacing(10);
    mongoGrid->setVerticalSpacing(6);
    mongoCountInput_ = new TextInput(QStringLiteral("100"), mongoPage);
    mongoCountInput_->setObjectName(QStringLiteral("dgMongoCount"));
    mongoSeedInput_ = new TextInput(QStringLiteral("1"), mongoPage);
    mongoSeedInput_->setObjectName(QStringLiteral("dgMongoSeed"));
    mongoBatchInput_ = new TextInput(QStringLiteral("500"), mongoPage);
    mongoBatchInput_->setObjectName(QStringLiteral("dgMongoBatchSize"));
    mongoIdStrategy_ = new Select(mongoPage);
    mongoIdStrategy_->setObjectName(QStringLiteral("dgMongoIdStrategy"));
    mongoIdStrategy_->addItem(trText(QStringLiteral("自动 ObjectId")), int(quesail::DocumentIdStrategy::ServerAuto));
    mongoIdStrategy_->addItem(trText(QStringLiteral("UUID v4")), int(quesail::DocumentIdStrategy::UuidV4));
    mongoIdStrategy_->addItem(trText(QStringLiteral("递增整数 _id")), int(quesail::DocumentIdStrategy::SequentialInt));
    mongoIdStrategy_->addItem(trText(QStringLiteral("顺序前缀 _id")), int(quesail::DocumentIdStrategy::SequentialPrefix));
    mongoIdPrefix_ = new TextInput(QStringLiteral("doc_"), mongoPage);
    mongoIdPrefix_->setObjectName(QStringLiteral("dgMongoIdPrefix"));
    mongoOrderedCheck_ = new CheckBox(QStringLiteral("ordered 按序写入"), mongoPage);
    mongoOrderedCheck_->setObjectName(QStringLiteral("dgMongoOrdered"));
    mongoOrderedCheck_->setChecked(true);
    mongoOutputMode_ = new Select(mongoPage);
    mongoOutputMode_->setObjectName(QStringLiteral("dgMongoOutputMode"));
    mongoOutputMode_->addItem(trText(QStringLiteral("直接批量写入集合")), QStringLiteral("direct"));
    mongoOutputMode_->addItem(trText(QStringLiteral("仅生成 insert 命令 JSON")), QStringLiteral("script_json"));
    mongoOutputMode_->addItem(trText(QStringLiteral("仅生成 mongosh insertMany 脚本")), QStringLiteral("script_mongosh"));

    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("文档数量")), mongoPage), 0, 0);
    mongoGrid->addWidget(mongoCountInput_, 0, 1);
    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("批量大小")), mongoPage), 0, 2);
    mongoGrid->addWidget(mongoBatchInput_, 0, 3);
    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("随机种子")), mongoPage), 0, 4);
    mongoGrid->addWidget(mongoSeedInput_, 0, 5);
    mongoGrid->addWidget(mongoOrderedCheck_, 0, 6, 1, 2);

    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("_id 策略")), mongoPage), 1, 0);
    mongoGrid->addWidget(mongoIdStrategy_, 1, 1);
    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("ID 前缀")), mongoPage), 1, 2);
    mongoGrid->addWidget(mongoIdPrefix_, 1, 3);
    mongoGrid->addWidget(new QLabel(trText(QStringLiteral("输出方式")), mongoPage), 1, 4);
    mongoGrid->addWidget(mongoOutputMode_, 1, 5, 1, 3);
    for (int col : {1, 3, 5}) mongoGrid->setColumnStretch(col, 1);
    configStack_->addWidget(mongoPage);

    configOuter->addWidget(configStack_);
    root->addWidget(configCard_);

    // 3. Field rules & Output preview splitter
    auto *splitter = new QSplitter(Qt::Horizontal, this);

    rulesCard_ = new QFrame(splitter);
    styleCardPanel(rulesCard_);
    auto *rulesLayout = new QVBoxLayout(rulesCard_);
    rulesLayout->setContentsMargins(10, 8, 10, 8);
    rulesLayout->setSpacing(6);
    auto *rulesToolbar = new QHBoxLayout;
    compactToolbarRow(rulesToolbar, 0, 0, 0);
    auto *rulesTitle = new QLabel(trText(QStringLiteral("字段生成规则")), rulesCard_);
    rulesTitle->setObjectName(QStringLiteral("sectionTitle"));
    addFieldBtn_ = new Button(QStringLiteral("添加字段"), QStringLiteral("dgAddFieldBtn"), QuickActionIcon::Add, rulesCard_);
    removeFieldBtn_ = new Button(QStringLiteral("移除字段"), QStringLiteral("dgRemoveFieldBtn"), QuickActionIcon::Remove, rulesCard_);
    resetFieldsBtn_ = new Button(QStringLiteral("默认字段"), QStringLiteral("dgResetFieldsBtn"), QuickActionIcon::Refresh, rulesCard_);
    importConfigBtn_ = new Button(QStringLiteral("导入配置"), QStringLiteral("dgImportConfigBtn"), QuickActionIcon::Import, rulesCard_);
    exportConfigBtn_ = new Button(QStringLiteral("导出配置"), QStringLiteral("dgExportConfigBtn"), QuickActionIcon::Export, rulesCard_);
    rulesToolbar->addWidget(rulesTitle);
    rulesToolbar->addStretch(1);
    rulesToolbar->addWidget(addFieldBtn_);
    rulesToolbar->addWidget(removeFieldBtn_);
    rulesToolbar->addWidget(resetFieldsBtn_);
    rulesToolbar->addWidget(importConfigBtn_);
    rulesToolbar->addWidget(exportConfigBtn_);
    rulesLayout->addLayout(rulesToolbar);

    fieldsTable_ = new QTableWidget(rulesCard_);
    fieldsTable_->setObjectName(QStringLiteral("dgFieldsTable"));
    fieldsTable_->setAlternatingRowColors(false);
    fieldsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fieldsTable_->verticalHeader()->hide();
    fieldsTable_->verticalHeader()->setDefaultSectionSize(28);
    rulesLayout->addWidget(fieldsTable_, 1);
    splitter->addWidget(rulesCard_);

    previewCard_ = new QFrame(splitter);
    styleCardPanel(previewCard_);
    auto *previewLayout = new QVBoxLayout(previewCard_);
    previewLayout->setContentsMargins(10, 8, 10, 8);
    previewLayout->setSpacing(6);
    auto *previewToolbar = new QHBoxLayout;
    compactToolbarRow(previewToolbar, 0, 0, 0);
    previewTitle_ = new QLabel(trText(QStringLiteral("输出与脚本预览")), previewCard_);
    previewTitle_->setObjectName(QStringLiteral("sectionTitle"));
    copyPreviewBtn_ = new Button(QStringLiteral("复制输出"), QStringLiteral("dgCopyPreviewBtn"), QuickActionIcon::Copy, previewCard_);
    exportScriptBtn_ = new Button(QStringLiteral("导出脚本"), QStringLiteral("dgExportScriptBtn"), QuickActionIcon::Export, previewCard_);
    openTargetBtn_ = new Button(QStringLiteral("发送至工作台"), QStringLiteral("dgOpenTargetBtn"), QuickActionIcon::Query, previewCard_);
    previewToolbar->addWidget(previewTitle_);
    previewToolbar->addStretch(1);
    previewToolbar->addWidget(copyPreviewBtn_);
    previewToolbar->addWidget(exportScriptBtn_);
    previewToolbar->addWidget(openTargetBtn_);
    previewLayout->addLayout(previewToolbar);

    previewEditor_ = new SqlEditor(previewCard_);
    previewEditor_->setObjectName(QStringLiteral("dgPreviewEditor"));
    previewEditor_->setReadOnly(true);
    previewLayout->addWidget(previewEditor_, 1);
    splitter->addWidget(previewCard_);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    // 4. Bottom progress + execute bar
    auto *bottomRow = new QHBoxLayout;
    compactToolbarRow(bottomRow, 0, 0, 0);
    progressBar_ = new QProgressBar(this);
    progressBar_->setObjectName(QStringLiteral("dgProgressBar"));
    progressBar_->setMaximumWidth(200);
    progressBar_->setVisible(false);
    statusLabel_ = new QLabel(trText(QStringLiteral("就绪：可先生成预览，或选择目标后直接写入。")), this);
    statusLabel_->setObjectName(QStringLiteral("dgStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    previewBtn_ = new Button(QStringLiteral("生成预览"), QStringLiteral("dgPreviewBtn"), QuickActionIcon::Search, this);
    runBtn_ = new Button(QStringLiteral("开始生成"), QStringLiteral("dgRunBtn"), QuickActionIcon::Run, this);
    runBtn_->setProperty("primary", true);
    stopBtn_ = new Button(QStringLiteral("停止"), QStringLiteral("dgStopBtn"), QuickActionIcon::Stop, this);
    stopBtn_->setVisible(false);
    bottomRow->addWidget(progressBar_);
    bottomRow->addWidget(statusLabel_, 1);
    bottomRow->addWidget(stopBtn_);
    bottomRow->addWidget(previewBtn_);
    bottomRow->addWidget(runBtn_);
    root->addLayout(bottomRow);

    connect(connectionSelect_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &DataGeneratorPane::onConnectionChanged);
    connect(scopeSelect_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &DataGeneratorPane::onScopeChanged);
    connect(objectSelect_, &QComboBox::currentTextChanged,
            this, &DataGeneratorPane::onTargetObjectChanged);
    connect(loadSchemaBtn_, &QToolButton::clicked,
            this, &DataGeneratorPane::loadTargetSchemaAsync);
    connect(addFieldBtn_, &QToolButton::clicked, this, [this] {
        addCustomFieldRow({QStringLiteral("custom_field"), QStringLiteral("keyword"),
                           QStringLiteral("series"), QStringLiteral("val_"), 0});
        refreshLocalPreviewSnippet();
    });
    connect(removeFieldBtn_, &QToolButton::clicked, this, &DataGeneratorPane::removeSelectedFieldRows);
    connect(resetFieldsBtn_, &QToolButton::clicked, this, [this] {
        relTableLoaded_ = false;
        relTableDef_.reset();
        populateDefaultStarterFields();
        refreshLocalPreviewSnippet();
        updateActionStates();
    });
    connect(importConfigBtn_, &QToolButton::clicked, this, &DataGeneratorPane::importGenerationConfig);
    connect(exportConfigBtn_, &QToolButton::clicked, this, &DataGeneratorPane::exportGenerationConfig);
    connect(copyPreviewBtn_, &QToolButton::clicked, this, &DataGeneratorPane::copyPreview);
    connect(exportScriptBtn_, &QToolButton::clicked, this, &DataGeneratorPane::exportGeneratedScript);
    connect(openTargetBtn_, &QToolButton::clicked, this, &DataGeneratorPane::openGeneratedInWorkbench);
    connect(previewBtn_, &QToolButton::clicked, this, [this] { startGeneration(true); });
    connect(runBtn_, &QToolButton::clicked, this, [this] { startGeneration(false); });
    connect(stopBtn_, &QToolButton::clicked, this, &DataGeneratorPane::stopGeneration);
    connect(fieldsTable_, &QTableWidget::cellChanged, this, [this](int, int) {
        if (!loadingSchema_) refreshLocalPreviewSnippet();
    });
    for (auto *combo : {relSizeMode_, relOutputMode_, esIdStrategy_, esRefreshPolicy_, esOutputMode_, mongoIdStrategy_, mongoOutputMode_}) {
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { updateActionStates(); refreshLocalPreviewSnippet(); });
    }
    for (auto *input : {esIdPrefix_, esRoutingField_, mongoIdPrefix_, esCountInput_, mongoCountInput_, relSizeInput_}) {
        connect(input, &QLineEdit::textChanged, this, [this] { refreshLocalPreviewSnippet(); });
    }
    connect(mongoOrderedCheck_, &QCheckBox::toggled, this, [this] { refreshLocalPreviewSnippet(); });
}

void DataGeneratorPane::applyThemeStyles() {
    if (previewEditor_) previewEditor_->refreshTheme();
}

void DataGeneratorPane::refreshConnections() {
    const QString prevId = currentProfileId();
    const QSignalBlocker blocker(connectionSelect_);
    connectionSelect_->clear();
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (!quesail::supportsUnifiedDataGeneration(p.driver))
                continue;
            connectionSelect_->addItem(quesail::ui::databaseIcon(p.driver), p.name, p.id);
        }
    }
    if (connectionSelect_->count() == 0) {
        connectionSelect_->addItem(trText(QStringLiteral("未配置受支持连接（仍可编辑字段规则）")), QString{});
    } else if (!prevId.isEmpty()) {
        const int idx = connectionSelect_->findData(prevId);
        if (idx >= 0) connectionSelect_->setCurrentIndex(idx);
    }
    onConnectionChanged();
}

void DataGeneratorPane::configureTarget(const QString &profileId, const quesail::CatalogNode &node) {
    refreshConnections();
    if (!profileId.isEmpty()) {
        const int idx = connectionSelect_->findData(profileId);
        if (idx >= 0) {
            const QSignalBlocker blocker(connectionSelect_);
            connectionSelect_->setCurrentIndex(idx);
        }
    }
    pendingDesiredScope_ = node.database;
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Relational &&
        !node.schema.isEmpty() && node.database != node.schema) {
        pendingDesiredScope_ = node.database;
    }
    activeNode_ = node;
    pendingDesiredObject_ = node.object;
    onConnectionChanged();

    if (!node.object.isEmpty()) {
        const QSignalBlocker objBlocker(objectSelect_);
        objectSelect_->setEditText(relationalObjectLabel(node, {}));
        loadTargetSchemaAsync();
    }
}

quesail::DatabaseKind DataGeneratorPane::currentDriver() const {
    const QString id = currentProfileId();
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == id) return p.driver;
        }
    }
    return quesail::DatabaseKind::SQLite;
}

quesail::DataGenerationTargetKind DataGeneratorPane::currentTargetKind() const {
    return quesail::dataGenerationTargetKind(currentDriver());
}

QString DataGeneratorPane::currentProfileId() const {
    return connectionSelect_ ? connectionSelect_->currentData().toString() : QString{};
}

std::optional<quesail::ConnectionProfile> DataGeneratorPane::resolveSelectedProfile(bool authenticateIfNeeded) {
    const QString id = currentProfileId();
    if (id.isEmpty()) return std::nullopt;
    if (authenticateIfNeeded && authenticate_)
        return authenticate_(id);
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == id) return p;
        }
    }
    return std::nullopt;
}

void DataGeneratorPane::onConnectionChanged() {
    ++connectionRequestSeq_;
    ++objectRequestSeq_;
    profileId = currentProfileId();
    relTableLoaded_ = false;
    relTableDef_.reset();
    fullGeneratedScript_.clear();
    updateEngineUi();
    populateDefaultStarterFields();
    refreshLocalPreviewSnippet();
    updateActionStates();
    if (!profileId.isEmpty())
        loadScopesAsync(pendingDesiredScope_);
}

void DataGeneratorPane::updateEngineUi() {
    const auto driver = currentDriver();
    const auto targetKind = quesail::dataGenerationTargetKind(driver);
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        configStack_->setCurrentIndex(1);
        engineBadge_->setText(trText(QStringLiteral("Elasticsearch · 索引 Bulk 生成")));
        scopeLabel_->setVisible(false);
        scopeSelect_->setVisible(false);
        objectLabel_->setText(trText(QStringLiteral("目标索引")));
        if (auto *edit = objectSelect_->lineEdit())
            edit->setPlaceholderText(trText(QStringLiteral("选择或输入索引名称（留空可生成脚本）")));
        openTargetBtn_->setText(trText(QStringLiteral("发送至 REST 控制台")));
        previewEditor_->setDiagnosticContext(driver);
    } else if (targetKind == quesail::DataGenerationTargetKind::MongoDb) {
        configStack_->setCurrentIndex(2);
        engineBadge_->setText(trText(QStringLiteral("MongoDB · 集合文档生成")));
        scopeLabel_->setVisible(true);
        scopeLabel_->setText(trText(QStringLiteral("数据库")));
        scopeSelect_->setVisible(true);
        objectLabel_->setText(trText(QStringLiteral("目标集合")));
        if (auto *edit = objectSelect_->lineEdit())
            edit->setPlaceholderText(trText(QStringLiteral("选择或输入集合名称（留空可生成脚本）")));
        openTargetBtn_->setText(trText(QStringLiteral("在查询页打开")));
        previewEditor_->setDiagnosticContext(driver);
    } else {
        configStack_->setCurrentIndex(0);
        engineBadge_->setText(trText(QStringLiteral("关系型数据库 · 表数据生成")));
        scopeLabel_->setVisible(true);
        scopeLabel_->setText(trText(QStringLiteral("库 / Schema")));
        scopeSelect_->setVisible(true);
        objectLabel_->setText(trText(QStringLiteral("目标表")));
        if (auto *edit = objectSelect_->lineEdit())
            edit->setPlaceholderText(trText(QStringLiteral("选择已有表，或留空生成 INSERT 脚本")));
        openTargetBtn_->setText(trText(QStringLiteral("在查询页打开")));
        previewEditor_->setDiagnosticContext(driver);
    }
}

void DataGeneratorPane::onScopeChanged() {
    ++objectRequestSeq_;
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Elasticsearch)
        return;
    loadObjectsAsync(pendingDesiredObject_);
}

void DataGeneratorPane::onTargetObjectChanged() {
    relTableLoaded_ = false;
    relTableDef_.reset();
    refreshLocalPreviewSnippet();
    updateActionStates();
}

void DataGeneratorPane::loadScopesAsync(const QString &desiredScope) {
    const auto profOpt = resolveSelectedProfile(false);
    if (!profOpt) return;
    const auto profile = *profOpt;
    const auto targetKind = quesail::dataGenerationTargetKind(profile.driver);
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        loadObjectsAsync(pendingDesiredObject_);
        return;
    }

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 connSeq = connectionRequestSeq_;
    auto *worker = QThread::create([guard, profile, targetKind, desiredScope, token, connSeq]() {
        QVector<quesail::CatalogNode> scopes;
        QString error;
        try {
            if (quesail::isFileDatabase(profile.driver)) {
                quesail::CatalogNode n;
                n.kind = QStringLiteral("database");
                n.database = profile.database.isEmpty() ? QStringLiteral("main") : profile.database;
                n.name = n.database;
                scopes << n;
            } else {
                auto db = quesail::connectDatabase(profile);
                quesail::CatalogNode rootNode;
                rootNode.kind = QStringLiteral("connection");
                const auto res = quesail::loadCatalog(*db, profile, rootNode, token);
                error = res.error;
                for (const auto &n : res.nodes) {
                    if (n.kind == QLatin1String("database") || n.kind == QLatin1String("schema"))
                        scopes << n;
                }
                if (scopes.isEmpty() && !profile.database.isEmpty()) {
                    quesail::CatalogNode fallback;
                    fallback.kind = QStringLiteral("database");
                    fallback.database = profile.database;
                    fallback.name = profile.database;
                    scopes << fallback;
                }
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        }
        Q_UNUSED(targetKind);
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, scopes, desiredScope, error, connSeq]() {
            if (!guard || guard->connectionRequestSeq_ != connSeq || guard->currentProfileId() != profileId) return;
            const QSignalBlocker blocker(guard->scopeSelect_);
            guard->scopeSelect_->clear();
            int matchIdx = -1;
            for (int i = 0; i < scopes.size(); ++i) {
                const auto &s = scopes.at(i);
                guard->scopeSelect_->addItem(generatorScopeLabel(s), QVariant::fromValue(s));
                if (!desiredScope.isEmpty() &&
                    (s.database.compare(desiredScope, Qt::CaseInsensitive) == 0 ||
                     s.schema.compare(desiredScope, Qt::CaseInsensitive) == 0)) {
                    matchIdx = i;
                }
            }
            if (matchIdx >= 0) guard->scopeSelect_->setCurrentIndex(matchIdx);
            if (!error.isEmpty()) {
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("读取库列表失败：%1")).arg(error));
            }
            guard->onScopeChanged();
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] {
        activeWorkers_.removeOne(worker);
        worker->deleteLater();
    });
    worker->start();
}

void DataGeneratorPane::loadObjectsAsync(const QString &desiredObject) {
    const auto profOpt = resolveSelectedProfile(false);
    if (!profOpt) return;
    const auto profile = *profOpt;
    const auto targetKind = quesail::dataGenerationTargetKind(profile.driver);
    const quesail::CatalogNode scopeNode = scopeSelect_->currentData().value<quesail::CatalogNode>();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 objSeq = objectRequestSeq_;
    auto *worker = QThread::create([guard, profile, targetKind, scopeNode, desiredObject, token, objSeq]() {
        QVector<quesail::CatalogNode> objects;
        QString error;
        try {
            if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
                auto db = quesail::connectDatabase(profile);
                quesail::CatalogNode folder;
                folder.kind = QStringLiteral("searchIndexes");
                const auto res = quesail::loadCatalog(*db, profile, folder, token);
                error = res.error;
                for (const auto &n : res.nodes) {
                    if (n.kind == QLatin1String("searchIndex") && !n.object.startsWith(QLatin1Char('.')))
                        objects << n;
                }
            } else if (targetKind == quesail::DataGenerationTargetKind::MongoDb) {
                const quesail::CatalogNode effectiveScope = scopeNode.kind.isEmpty()
                    ? quesail::CatalogNode{QStringLiteral("database"), profile.database, {}, {}, {}}
                    : scopeNode;
                const auto scoped = quesail::scopeDatabase(profile, effectiveScope);
                auto db = quesail::connectDatabase(scoped);
                const auto res = quesail::loadCatalog(*db, scoped, effectiveScope, token);
                error = res.error;
                for (const auto &n : res.nodes) {
                    if (n.kind == QLatin1String("mongoCollection") && !n.object.startsWith(QLatin1String("system.")))
                        objects << n;
                }
            } else {
                const quesail::CatalogNode effectiveScope = scopeNode.kind.isEmpty()
                    ? quesail::CatalogNode{QStringLiteral("database"), profile.database, {}, {}, {}}
                    : scopeNode;
                const auto scoped = quesail::scopeDatabase(profile, effectiveScope);
                auto db = quesail::connectDatabase(scoped);
                objects = collectRelationalTables(*db, scoped, effectiveScope, token);
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, objects, scopeNode, desiredObject, error, objSeq]() {
            if (!guard || guard->objectRequestSeq_ != objSeq || guard->currentProfileId() != profileId) return;
            const QString typed = guard->objectSelect_->currentText().trimmed();
            const QSignalBlocker blocker(guard->objectSelect_);
            guard->objectSelect_->clear();
            int matchIdx = -1;
            const QString target = !desiredObject.isEmpty() ? desiredObject : typed;
            for (int i = 0; i < objects.size(); ++i) {
                const auto &o = objects.at(i);
                const QString label = relationalObjectLabel(o, scopeNode);
                guard->objectSelect_->addItem(label, QVariant::fromValue(o));
                if (!target.isEmpty() &&
                    (o.object.compare(target, Qt::CaseInsensitive) == 0 ||
                     label.compare(target, Qt::CaseInsensitive) == 0)) {
                    matchIdx = i;
                }
            }
            if (matchIdx >= 0) {
                guard->objectSelect_->setCurrentIndex(matchIdx);
            } else if (!target.isEmpty()) {
                guard->objectSelect_->setEditText(target);
            } else {
                guard->objectSelect_->setCurrentIndex(-1);
                guard->objectSelect_->setEditText({});
            }
            if (!error.isEmpty()) {
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("读取对象列表失败：%1")).arg(error));
            }
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] {
        activeWorkers_.removeOne(worker);
        worker->deleteLater();
    });
    worker->start();
}

void DataGeneratorPane::loadTargetSchemaAsync() {
    const QString objText = objectSelect_->currentText().trimmed();
    if (objText.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("未指定目标对象，已使用默认示例字段规则。")));
        return;
    }
    const auto profOpt = resolveSelectedProfile(true);
    if (!profOpt) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请先选择有效的数据库连接。")));
        return;
    }
    const auto profile = *profOpt;
    const auto targetKind = quesail::dataGenerationTargetKind(profile.driver);
    quesail::CatalogNode node = objectSelect_->currentData().value<quesail::CatalogNode>();
    if (node.object.isEmpty()) {
        node.object = objText;
        const auto scopeNode = scopeSelect_->currentData().value<quesail::CatalogNode>();
        node.database = scopeNode.database.isEmpty() ? profile.database : scopeNode.database;
        node.schema = scopeNode.schema;
        if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch)
            node.kind = QStringLiteral("searchIndex");
        else if (targetKind == quesail::DataGenerationTargetKind::MongoDb)
            node.kind = QStringLiteral("mongoCollection");
        else
            node.kind = QStringLiteral("table");
    }

    loadingSchema_ = true;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在读取目标结构…")));
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 connSeq = connectionRequestSeq_;
    auto *worker = QThread::create([guard, profile, targetKind, node, token, connSeq]() {
        QString error;
        std::optional<quesail::TableDefinition> relDef;
        QVector<quesail::DocumentFieldSpec> docFields;
        try {
            if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
                auto db = quesail::connectDatabase(profile);
                const QJsonObject cmd{{QStringLiteral("operation"), QStringLiteral("mapping")},
                                      {QStringLiteral("index"), node.object}};
                quesail::QueryLimits limits;
                limits.maxRows = 50;
                const auto res = db->execute(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Compact)), limits, token);
                if (!res.error.isEmpty()) error = res.error;
                else if (!res.rows.isEmpty() && res.rows.first().size() >= 2) {
                    const auto doc = QJsonDocument::fromJson(res.rows.first().at(1).toString().toUtf8());
                    docFields = quesail::inferElasticsearchFieldsFromMapping(doc.object(), node.object);
                }
            } else if (targetKind == quesail::DataGenerationTargetKind::MongoDb) {
                const auto scoped = quesail::scopeDatabase(profile, node);
                auto db = quesail::connectDatabase(scoped);
                const QJsonObject cmd{{QStringLiteral("find"), node.object},
                                      {QStringLiteral("limit"), 20}};
                quesail::QueryLimits limits;
                limits.maxRows = 20;
                const auto res = db->execute(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Compact)), limits, token);
                if (!res.error.isEmpty()) error = res.error;
                else {
                    QVector<QJsonObject> docs;
                    for (const auto &row : res.rows) {
                        for (const auto &cell : row) {
                            const auto parsed = QJsonDocument::fromJson(cell.toString().toUtf8());
                            if (parsed.isObject()) {
                                docs << parsed.object();
                                break;
                            }
                        }
                    }
                    docFields = quesail::inferMongoFieldsFromSample(docs);
                }
            } else {
                const auto scoped = quesail::scopeDatabase(profile, node);
                auto db = quesail::connectDatabase(scoped);
                relDef = quesail::readTableDefinition(*db, scoped, node, token, false);
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        }

        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, targetKind, node, relDef, docFields, error, connSeq]() {
            if (!guard || guard->connectionRequestSeq_ != connSeq || guard->currentProfileId() != profileId) return;
            guard->loadingSchema_ = false;
            guard->activeNode_ = node;
            if (!error.isEmpty()) {
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("读取结构失败：%1")).arg(error));
                guard->updateActionStates();
                return;
            }
            if (targetKind == quesail::DataGenerationTargetKind::Relational && relDef) {
                guard->relTableLoaded_ = true;
                guard->relTableDef_ = relDef;
                guard->populateRelationalTableFields(*relDef);
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("已加载表 %1（%2 列）")).arg(node.object).arg(relDef->columns.size()));
            } else if (!docFields.isEmpty()) {
                guard->populateDocumentFields(docFields);
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("已从 %1 推断 %2 个字段规则")).arg(node.object).arg(docFields.size()));
            } else {
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("目标暂未定义字段，可继续使用当前规则或手动添加字段。")));
            }
            guard->refreshLocalPreviewSnippet();
            guard->updateActionStates();
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] {
        activeWorkers_.removeOne(worker);
        worker->deleteLater();
    });
    worker->start();
}

void DataGeneratorPane::populateDefaultStarterFields() {
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Relational) {
        const QVector<quesail::DocumentFieldSpec> starter{
            {QStringLiteral("id"), QStringLiteral("BIGINT"), QStringLiteral("sequence"), QStringLiteral("1"), 0},
            {QStringLiteral("title"), QStringLiteral("VARCHAR(120)"), QStringLiteral("series"), QStringLiteral("row_"), 0},
            {QStringLiteral("status"), QStringLiteral("VARCHAR(32)"), QStringLiteral("choice"), QStringLiteral("active@60;pending@25;closed@15"), 0},
            {QStringLiteral("amount"), QStringLiteral("DECIMAL(12,2)"), QStringLiteral("number"), QStringLiteral("10..999.99"), 0},
            {QStringLiteral("created_at"), QStringLiteral("TIMESTAMP"), QStringLiteral("temporal"),
             quesail::documentGenerationRuleExample(QStringLiteral("temporal")), 0}
        };
        populateDocumentFields(starter);
        return;
    }
    populateDocumentFields(quesail::defaultDocumentFieldSpecs(currentDriver()));
}

void DataGeneratorPane::populateRelationalTableFields(const quesail::TableDefinition &def) {
    const QSignalBlocker blocker(fieldsTable_);
    fieldsTable_->clear();
    fieldsTable_->setColumnCount(5);
    fieldsTable_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("列名")),
        quesail::trText(QStringLiteral("字段类型")),
        quesail::trText(QStringLiteral("生成规则")),
        quesail::trText(QStringLiteral("规则参数")),
        quesail::trText(QStringLiteral("分布"))
    });
    fieldsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);

    const auto suggested = quesail::suggestedGenerationRules(def, currentDriver());
    const auto ruleKeys = quesail::generationRuleKeys();
    const auto ruleLabels = quesail::generationRuleLabels();

    fieldsTable_->setRowCount(def.columns.size());
    for (int r = 0; r < def.columns.size(); ++r) {
        const auto &col = def.columns.at(r);
        const auto ruleObj = suggested.value(col.name).toObject();
        const QString kind = ruleObj.value(QLatin1String("kind")).toString(QStringLiteral("default"));
        const QString value = ruleObj.value(QLatin1String("value")).toString();
        const QString dist = ruleObj.value(QLatin1String("distribution")).toString(QStringLiteral("均匀"));

        auto *nameItem = new QTableWidgetItem(col.name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        fieldsTable_->setItem(r, 0, nameItem);

        auto *typeItem = new QTableWidgetItem(col.type);
        typeItem->setFlags(typeItem->flags() & ~Qt::ItemIsEditable);
        fieldsTable_->setItem(r, 1, typeItem);

        auto *ruleCombo = new quesail::ui::Select(fieldsTable_);
        for (int i = 0; i < ruleKeys.size() && i < ruleLabels.size(); ++i)
            ruleCombo->addItem(quesail::trText(ruleLabels.at(i)), ruleKeys.at(i));
        if (const int kIdx = ruleCombo->findData(kind); kIdx >= 0)
            ruleCombo->setCurrentIndex(kIdx);
        connect(ruleCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, r, ruleCombo, col] {
            const QString k = ruleCombo->currentData().toString();
            if (auto *paramItem = fieldsTable_->item(r, 3); paramItem && paramItem->text().trimmed().isEmpty()) {
                paramItem->setText(quesail::generationRuleExample(k, col));
            }
            refreshLocalPreviewSnippet();
        });
        fieldsTable_->setCellWidget(r, 2, ruleCombo);

        fieldsTable_->setItem(r, 3, new QTableWidgetItem(value));

        auto *distCombo = new quesail::ui::Select(fieldsTable_);
        distCombo->addItem(quesail::trText(QStringLiteral("均匀")), QStringLiteral("均匀"));
        distCombo->addItem(quesail::trText(QStringLiteral("偏低")), QStringLiteral("偏低"));
        distCombo->addItem(quesail::trText(QStringLiteral("偏高")), QStringLiteral("偏高"));
        distCombo->addItem(quesail::trText(QStringLiteral("钟形")), QStringLiteral("钟形"));
        if (const int dIdx = distCombo->findData(dist); dIdx >= 0)
            distCombo->setCurrentIndex(dIdx);
        connect(distCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshLocalPreviewSnippet(); });
        fieldsTable_->setCellWidget(r, 4, distCombo);
    }
}

void DataGeneratorPane::populateDocumentFields(const QVector<quesail::DocumentFieldSpec> &fields) {
    const QSignalBlocker blocker(fieldsTable_);
    fieldsTable_->clear();
    fieldsTable_->setRowCount(0);
    fieldsTable_->setColumnCount(5);
    const bool relationalMode = currentTargetKind() == quesail::DataGenerationTargetKind::Relational;
    fieldsTable_->setHorizontalHeaderLabels({
        relationalMode ? quesail::trText(QStringLiteral("列名")) : quesail::trText(QStringLiteral("字段路径")),
        quesail::trText(QStringLiteral("字段类型")),
        quesail::trText(QStringLiteral("生成规则")),
        quesail::trText(QStringLiteral("规则参数")),
        quesail::trText(QStringLiteral("空值比例(%)"))
    });
    fieldsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);

    for (const auto &f : fields)
        addCustomFieldRow(f);
}

void DataGeneratorPane::addCustomFieldRow(const quesail::DocumentFieldSpec &spec) {
    const QSignalBlocker blocker(fieldsTable_);
    const int r = fieldsTable_->rowCount();
    fieldsTable_->insertRow(r);
    fieldsTable_->setItem(r, 0, new QTableWidgetItem(spec.name));

    auto *typeCombo = new quesail::ui::Select(fieldsTable_);
    typeCombo->setEditable(true);
    for (const char *t : {"keyword", "text", "long", "double", "boolean", "date", "geo_point", "ip", "array"})
        typeCombo->addItem(QString::fromLatin1(t));
    if (!spec.fieldType.isEmpty())
        typeCombo->setEditText(spec.fieldType);
    connect(typeCombo, &QComboBox::currentTextChanged, this, [this] { refreshLocalPreviewSnippet(); });
    fieldsTable_->setCellWidget(r, 1, typeCombo);

    auto *ruleCombo = new quesail::ui::Select(fieldsTable_);
    const auto keys = quesail::documentGenerationRuleKeys();
    const auto labels = quesail::documentGenerationRuleLabels();
    for (int i = 0; i < keys.size() && i < labels.size(); ++i)
        ruleCombo->addItem(quesail::trText(labels.at(i)), keys.at(i));
    if (const int kIdx = ruleCombo->findData(spec.ruleKind); kIdx >= 0)
        ruleCombo->setCurrentIndex(kIdx);
    connect(ruleCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, ruleCombo, typeCombo] {
        // Locate current row dynamically in case prior rows were removed.
        for (int row = 0; row < fieldsTable_->rowCount(); ++row) {
            if (fieldsTable_->cellWidget(row, 2) == ruleCombo) {
                if (auto *item = fieldsTable_->item(row, 3)) {
                    const QString ex = quesail::documentGenerationRuleExample(
                        ruleCombo->currentData().toString(), typeCombo->currentText());
                    if (!ex.isEmpty()) item->setText(ex);
                }
                break;
            }
        }
        refreshLocalPreviewSnippet();
    });
    fieldsTable_->setCellWidget(r, 2, ruleCombo);

    fieldsTable_->setItem(r, 3, new QTableWidgetItem(spec.ruleParam));
    fieldsTable_->setItem(r, 4, new QTableWidgetItem(QString::number(qBound(0, spec.nullPercent, 100))));
    Q_UNUSED(relRuleLabelForKey);
    Q_UNUSED(docRuleLabelForKey);
}

void DataGeneratorPane::removeSelectedFieldRows() {
    if (relTableLoaded_) return;
    QSet<int> rows;
    for (const auto *item : fieldsTable_->selectedItems())
        rows.insert(item->row());
    QList<int> sorted = rows.values();
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    const QSignalBlocker blocker(fieldsTable_);
    for (int r : sorted)
        fieldsTable_->removeRow(r);
    refreshLocalPreviewSnippet();
}

quesail::DocumentGenerationSpec DataGeneratorPane::buildDocumentSpec(bool forceScriptOnly) const {
    quesail::DocumentGenerationSpec spec;
    const auto targetKind = currentTargetKind();
    spec.targetKind = targetKind;
    if (scopeSelect_->isVisible()) {
        const auto sc = scopeSelect_->currentData().value<quesail::CatalogNode>();
        spec.database = sc.database.isEmpty() ? scopeSelect_->currentText().trimmed() : sc.database;
    }
    spec.targetObject = objectSelect_->currentText().trimmed();

    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        spec.count = qBound(qint64(1), esCountInput_->text().trimmed().toLongLong(), qint64(100000));
        spec.seed = quint64(qMax<qint64>(1, esSeedInput_->text().trimmed().toLongLong()));
        spec.batchSize = qBound(1, esBatchInput_->text().trimmed().toInt(), 5000);
        spec.idStrategy = static_cast<quesail::DocumentIdStrategy>(esIdStrategy_->currentData().toInt());
        spec.idPrefix = esIdPrefix_->text().trimmed();
        spec.esRefreshPolicy = esRefreshPolicy_->currentData().toString();
        spec.esRoutingField = esRoutingField_->text().trimmed();
        spec.outputMode = (forceScriptOnly || esOutputMode_->currentData().toString() == QLatin1String("script"))
            ? quesail::DocumentOutputMode::ScriptOnly
            : quesail::DocumentOutputMode::DirectWrite;
    } else if (targetKind == quesail::DataGenerationTargetKind::MongoDb) {
        spec.count = qBound(qint64(1), mongoCountInput_->text().trimmed().toLongLong(), qint64(100000));
        spec.seed = quint64(qMax<qint64>(1, mongoSeedInput_->text().trimmed().toLongLong()));
        spec.batchSize = qBound(1, mongoBatchInput_->text().trimmed().toInt(), 5000);
        spec.idStrategy = static_cast<quesail::DocumentIdStrategy>(mongoIdStrategy_->currentData().toInt());
        spec.idPrefix = mongoIdPrefix_->text().trimmed();
        spec.mongoOrdered = mongoOrderedCheck_->isChecked();
        spec.outputMode = (forceScriptOnly || mongoOutputMode_->currentData().toString() != QLatin1String("direct"))
            ? quesail::DocumentOutputMode::ScriptOnly
            : quesail::DocumentOutputMode::DirectWrite;
    } else {
        spec.count = qBound(qint64(1), relSizeInput_->text().trimmed().toLongLong(), qint64(5000));
        spec.seed = quint64(qMax<qint64>(1, relSeedInput_->text().trimmed().toLongLong()));
        spec.outputMode = quesail::DocumentOutputMode::ScriptOnly;
    }

    for (int r = 0; r < fieldsTable_->rowCount(); ++r) {
        const auto *nameItem = fieldsTable_->item(r, 0);
        if (!nameItem || nameItem->text().trimmed().isEmpty()) continue;
        quesail::DocumentFieldSpec f;
        f.name = nameItem->text().trimmed();
        if (auto *typeCombo = qobject_cast<QComboBox *>(fieldsTable_->cellWidget(r, 1)))
            f.fieldType = typeCombo->currentText().trimmed();
        else if (auto *typeItem = fieldsTable_->item(r, 1))
            f.fieldType = typeItem->text().trimmed();
        if (auto *ruleCombo = qobject_cast<QComboBox *>(fieldsTable_->cellWidget(r, 2)))
            f.ruleKind = ruleCombo->currentData().toString();
        if (auto *paramItem = fieldsTable_->item(r, 3))
            f.ruleParam = paramItem->text().trimmed();
        if (auto *nullItem = fieldsTable_->item(r, 4))
            f.nullPercent = qBound(0, nullItem->text().trimmed().toInt(), 100);
        spec.fields.push_back(std::move(f));
    }
    return spec;
}

quesail::TableTask DataGeneratorPane::buildRelationalTask(bool preview) const {
    quesail::TableTask task;
    task.action = quesail::TableAction::GenerateData;
    quesail::CatalogNode node = objectSelect_->currentData().value<quesail::CatalogNode>();
    if (node.object.isEmpty()) {
        const auto sc = scopeSelect_->currentData().value<quesail::CatalogNode>();
        node.kind = QStringLiteral("table");
        node.database = sc.database;
        node.schema = sc.schema;
        node.object = objectSelect_->currentText().trimmed();
    }
    task.node = node;
    const bool byCap = relSizeMode_->currentData().toString() == QLatin1String("capacity");
    task.generation.sizeMode = byCap ? quesail::GenerationSizeMode::Capacity : quesail::GenerationSizeMode::Rows;
    task.generation.size = relSizeInput_->text().trimmed();
    if (!byCap)
        task.maxRows = int(qBound<qint64>(1, relSizeInput_->text().trimmed().toLongLong(), quesail::maximumGenerationRows));
    task.generation.seed = quint64(qMax<qint64>(1, relSeedInput_->text().trimmed().toLongLong()));
    task.generation.preview = preview;

    QJsonObject rules;
    for (int r = 0; r < fieldsTable_->rowCount(); ++r) {
        const auto *nameItem = fieldsTable_->item(r, 0);
        if (!nameItem) continue;
        QJsonObject entry;
        if (auto *ruleCombo = qobject_cast<QComboBox *>(fieldsTable_->cellWidget(r, 2)))
            entry.insert(QStringLiteral("kind"), ruleCombo->currentData().toString());
        if (auto *paramItem = fieldsTable_->item(r, 3))
            entry.insert(QStringLiteral("value"), paramItem->text().trimmed());
        if (auto *distCombo = qobject_cast<QComboBox *>(fieldsTable_->cellWidget(r, 4)))
            entry.insert(QStringLiteral("distribution"), distCombo->currentData().toString());
        rules.insert(nameItem->text(), entry);
    }
    task.generationRules = rules;
    return task;
}

void DataGeneratorPane::refreshLocalPreviewSnippet() {
    const auto targetKind = currentTargetKind();
    auto spec = buildDocumentSpec(true);
    if (spec.fields.isEmpty()) {
        previewEditor_->setPlainText({});
        return;
    }
    if (targetKind == quesail::DataGenerationTargetKind::Relational) {
        if (relTableLoaded_) return; // Avoid overwriting real preview rows on unrelated clicks
        const int sampleCount = qBound(1, int(spec.count), 5);
        const auto docs = quesail::generateDocumentBatch(spec, 0, sampleCount);
        const quesail::TableDefinition def = buildSyntheticRelationalTable(spec.targetObject, spec.fields);
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = spec.database;
        node.object = spec.targetObject.isEmpty() ? QStringLiteral("sample_table") : spec.targetObject;
        const auto qres = documentsToQueryResult(spec.fields, docs);
        previewEditor_->setPlainText(quesail::formatRelationalInsertSql(currentDriver(), node, def, qres, 5));
        return;
    }
    const int sampleCount = qBound(1, int(spec.count), 5);
    const auto docs = quesail::generateDocumentBatch(spec, 0, sampleCount);
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        previewEditor_->setPlainText(quesail::formatElasticsearchBulkNdjson(spec.targetObject, docs, spec, 0));
    } else {
        const bool mongosh = mongoOutputMode_->currentData().toString() == QLatin1String("script_mongosh");
        previewEditor_->setPlainText(quesail::formatMongoInsertScript(spec.targetObject, docs, spec.mongoOrdered, mongosh));
    }
}

void DataGeneratorPane::startGeneration(bool preview) {
    if (running_) return;
    const auto targetKind = currentTargetKind();
    const bool wantsDirect =
        !preview &&
        ((targetKind == quesail::DataGenerationTargetKind::Elasticsearch &&
          esOutputMode_->currentData().toString() == QLatin1String("direct")) ||
         (targetKind == quesail::DataGenerationTargetKind::MongoDb &&
          mongoOutputMode_->currentData().toString() == QLatin1String("direct")) ||
         (targetKind == quesail::DataGenerationTargetKind::Relational &&
          relOutputMode_->currentData().toString() == QLatin1String("direct")));

    const auto profOpt = resolveSelectedProfile(wantsDirect);
    const quesail::ConnectionProfile profile = profOpt.value_or(quesail::ConnectionProfile{});

    // Offline / Script / Preview without a loaded relational table
    if (targetKind == quesail::DataGenerationTargetKind::Relational && (!relTableLoaded_ || !profOpt)) {
        if (wantsDirect) {
            if (!profOpt) {
                quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("无法直接写入")),
                                                    trText(QStringLiteral("请先选择有效的关系型数据库连接。")));
                return;
            }
            if (!relTableLoaded_) {
                quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("请先读取目标表结构")),
                                                    trText(QStringLiteral("直接写入关系型表前，请先选择表并点击“读取结构”（或将输出方式切换为“仅生成 INSERT SQL 脚本”）。")));
                return;
            }
        }
        auto spec = buildDocumentSpec(true);
        const qint64 take = preview ? qMin(spec.count, qint64(5)) : qBound(qint64(1), spec.count, qint64(5000));
        const auto docs = quesail::generateDocumentBatch(spec, 0, int(take));
        const quesail::TableDefinition def = buildSyntheticRelationalTable(spec.targetObject, spec.fields);
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = spec.database;
        node.object = spec.targetObject.isEmpty() ? QStringLiteral("sample_table") : spec.targetObject;
        const QString sql = quesail::formatRelationalInsertSql(currentDriver(), node, def,
                                                               documentsToQueryResult(spec.fields, docs), int(take));
        fullGeneratedScript_ = sql;
        previewEditor_->setPlainText(sql);
        statusLabel_->setText(preview
            ? quesail::trText(QStringLiteral("已生成 %1 条 INSERT SQL 预览（未写入数据库）。")).arg(take)
            : quesail::trText(QStringLiteral("已生成 %1 条 INSERT SQL 脚本。")).arg(take));
        updateActionStates();
        return;
    }

    if (wantsDirect && profile.readOnly) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("只读连接")),
                                            trText(QStringLiteral("当前连接处于只读模式，可切换为“仅生成脚本”输出方式。")));
        return;
    }

    if (cancel_) cancel_->store(true);
    cancel_ = quesail::cancellation();
    running_ = true;
    progressBar_->setVisible(true);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    statusLabel_->setText(preview ? trText(QStringLiteral("正在生成预览…")) : trText(QStringLiteral("正在执行数据生成…")));
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;

    if (targetKind == quesail::DataGenerationTargetKind::Relational) {
        const quesail::TableTask task = buildRelationalTask(preview || relOutputMode_->currentData().toString() == QLatin1String("script"));
        const auto def = *relTableDef_;
        const auto scoped = quesail::scopeDatabase(profile, task.node);
        const bool scriptOnly = preview || relOutputMode_->currentData().toString() == QLatin1String("script");

        auto *worker = QThread::create([guard, scoped, task, def, scriptOnly, token]() {
            const auto outcome = quesail::runTableTask(
                scoped, task, token, {},
                [guard](const quesail::TaskProgress &progress) {
                    const qint64 done = progress.done;
                    const qint64 total = progress.total;
                    QMetaObject::invokeMethod(qApp, [guard, done, total]() {
                        if (!guard || !guard->running_) return;
                        if (total > 0) {
                            guard->progressBar_->setValue(int(std::clamp(100.0 * double(done) / double(total), 0.0, 100.0)));
                            guard->statusLabel_->setText(quesail::trText(QStringLiteral("正在生成：%1 / %2 行"))
                                                             .arg(QLocale().toString(done), QLocale().toString(total)));
                        }
                    }, Qt::QueuedConnection);
                });

            QString sqlPreview;
            if (!outcome.result.columns.isEmpty() && !outcome.result.rows.isEmpty()) {
                sqlPreview = quesail::formatRelationalInsertSql(scoped.driver, task.node, def, outcome.result, 128);
            }
            QMetaObject::invokeMethod(qApp, [guard, outcome, sqlPreview, scriptOnly, id = scoped.id]() {
                if (!guard) return;
                guard->running_ = false;
                guard->progressBar_->setVisible(false);
                if (!outcome.error.isEmpty()) {
                    guard->statusLabel_->setText(quesail::trText(QStringLiteral("生成失败：%1")).arg(outcome.error));
                    quesail::ui::MessageDialog::warning(guard, quesail::trText(QStringLiteral("数据生成失败")), outcome.error);
                } else {
                    if (!sqlPreview.isEmpty()) {
                        guard->fullGeneratedScript_ = sqlPreview;
                        guard->previewEditor_->setPlainText(sqlPreview);
                    }
                    guard->statusLabel_->setText(outcome.report.isEmpty()
                        ? quesail::trText(QStringLiteral("数据生成完成"))
                        : outcome.report);
                    if (!scriptOnly && outcome.applied && guard->onMutated_)
                        guard->onMutated_(id);
                }
                guard->updateActionStates();
            }, Qt::QueuedConnection);
        });
        worker->setStackSize(quesail::sql::compiler::workerStackBytes);
        activeWorkers_.append(worker);
        connect(worker, &QThread::finished, this, [this, worker] {
            activeWorkers_.removeOne(worker);
            worker->deleteLater();
        });
        worker->start();
        return;
    }

    auto spec = buildDocumentSpec(preview);
    if (preview) spec.count = qMin<qint64>(spec.count, 5);
    const bool mongoshStyle = targetKind == quesail::DataGenerationTargetKind::MongoDb &&
                              mongoOutputMode_->currentData().toString() == QLatin1String("script_mongosh");

    auto *worker = QThread::create([guard, profile, spec, preview, mongoshStyle, token]() {
        quesail::DocumentGenerationResult res;
        if (mongoshStyle && spec.outputMode == quesail::DocumentOutputMode::ScriptOnly) {
            const qint64 take = qBound(qint64(1), spec.count, qint64(5000));
            const auto docs = quesail::generateDocumentBatch(spec, 0, int(take));
            res.applied = true;
            res.generatedCount = take;
            res.samplePreview = quesail::formatMongoInsertScript(spec.targetObject, docs.mid(0, qMin(int(docs.size()), 5)),
                                                                 spec.mongoOrdered, true);
            res.fullOutputScript = quesail::formatMongoInsertScript(spec.targetObject, docs, spec.mongoOrdered, true);
            res.report = quesail::trText(QStringLiteral("已生成 %1 条 mongosh insertMany 脚本。")).arg(QLocale().toString(take));
        } else {
            res = quesail::executeDocumentDataGeneration(
                profile, spec, token,
                [guard](qint64 done, qint64 total) {
                    QMetaObject::invokeMethod(qApp, [guard, done, total]() {
                        if (!guard || !guard->running_) return;
                        if (total > 0) {
                            guard->progressBar_->setValue(int(std::clamp(100.0 * double(done) / double(total), 0.0, 100.0)));
                            guard->statusLabel_->setText(quesail::trText(QStringLiteral("正在写入：%1 / %2 条"))
                                                             .arg(QLocale().toString(done), QLocale().toString(total)));
                        }
                    }, Qt::QueuedConnection);
                });
        }
        QMetaObject::invokeMethod(qApp, [guard, res, preview, spec, id = profile.id]() {
            if (!guard) return;
            guard->running_ = false;
            guard->progressBar_->setVisible(false);
            if (!res.error.isEmpty()) {
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("执行失败：%1")).arg(res.error));
                quesail::ui::MessageDialog::warning(guard, quesail::trText(QStringLiteral("数据生成失败")), res.error);
            } else {
                const QString display = !res.fullOutputScript.isEmpty() ? res.fullOutputScript : res.samplePreview;
                if (!display.isEmpty()) {
                    guard->fullGeneratedScript_ = display;
                    guard->previewEditor_->setPlainText(display);
                }
                guard->statusLabel_->setText(preview
                    ? quesail::trText(QStringLiteral("已生成 %1 条输出预览（未写入目标）。")).arg(res.generatedCount)
                    : res.report);
                if (!preview && spec.outputMode == quesail::DocumentOutputMode::DirectWrite &&
                    res.applied && guard->onMutated_) {
                    guard->onMutated_(id);
                }
            }
            guard->updateActionStates();
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] {
        activeWorkers_.removeOne(worker);
        worker->deleteLater();
    });
    worker->start();
}

void DataGeneratorPane::stopGeneration() {
    if (cancel_) cancel_->store(true);
    stopBtn_->setEnabled(false);
    statusLabel_->setText(trText(QStringLiteral("正在停止数据生成…")));
}

void DataGeneratorPane::updateActionStates() {
    const bool busy = running_ || loadingSchema_;
    const bool relationalCustom = currentTargetKind() == quesail::DataGenerationTargetKind::Relational;
    addFieldBtn_->setEnabled(!busy && !(relationalCustom && relTableLoaded_));
    removeFieldBtn_->setEnabled(!busy && !(relationalCustom && relTableLoaded_));
    resetFieldsBtn_->setEnabled(!busy);
    loadSchemaBtn_->setEnabled(!busy && !currentProfileId().isEmpty() && !objectSelect_->currentText().trimmed().isEmpty());
    previewBtn_->setEnabled(!busy && fieldsTable_->rowCount() > 0);
    runBtn_->setEnabled(!busy && fieldsTable_->rowCount() > 0);
    stopBtn_->setVisible(running_);
    stopBtn_->setEnabled(running_);
    esIdPrefix_->setEnabled(esIdStrategy_->currentData().toInt() == int(quesail::DocumentIdStrategy::SequentialPrefix));
    mongoIdPrefix_->setEnabled(mongoIdStrategy_->currentData().toInt() == int(quesail::DocumentIdStrategy::SequentialPrefix));
    copyPreviewBtn_->setEnabled(!previewEditor_->toPlainText().trimmed().isEmpty());
    exportScriptBtn_->setEnabled(fieldsTable_->rowCount() > 0);
    openTargetBtn_->setEnabled(!previewEditor_->toPlainText().trimmed().isEmpty());
}

void DataGeneratorPane::copyPreview() {
    const QString text = !fullGeneratedScript_.isEmpty() ? fullGeneratedScript_ : previewEditor_->toPlainText();
    if (text.isEmpty()) return;
    if (auto *clip = QApplication::clipboard())
        clip->setText(text);
    statusLabel_->setText(trText(QStringLiteral("已复制生成输出内容。")));
}

void DataGeneratorPane::exportGeneratedScript() {
    const auto targetKind = currentTargetKind();
    QString content = !fullGeneratedScript_.isEmpty() ? fullGeneratedScript_ : previewEditor_->toPlainText();
    if (content.isEmpty()) {
        refreshLocalPreviewSnippet();
        content = previewEditor_->toPlainText();
    }
    if (content.isEmpty()) return;

    QString filter = trText(QStringLiteral("SQL 脚本 (*.sql);;所有文件 (*)"));
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch)
        filter = trText(QStringLiteral("Bulk NDJSON (*.ndjson);;JSON (*.json);;所有文件 (*)"));
    else if (targetKind == quesail::DataGenerationTargetKind::MongoDb)
        filter = trText(QStringLiteral("JSON / 脚本 (*.json *.js);;所有文件 (*)"));

    const auto prof = resolveSelectedProfile(false).value_or(quesail::ConnectionProfile{});
    const auto ctx = quesail::ui::exportContext(prof, {}, {});
    const QString base = objectSelect_->currentText().trimmed().isEmpty()
        ? QStringLiteral("generated-data")
        : (QStringLiteral("generated-") + objectSelect_->currentText().trimmed());
    const QString path = quesail::ui::chooseExportFile(this, trText(QStringLiteral("导出数据生成脚本")), ctx, base, filter);
    if (path.isEmpty()) return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content.toUtf8()) == -1 || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("导出失败")),
                                            trText(QStringLiteral("无法写入脚本文件。")));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出脚本：%1")).arg(QFileInfo(path).fileName()));
}

void DataGeneratorPane::openGeneratedInWorkbench() {
    const QString text = !fullGeneratedScript_.isEmpty() ? fullGeneratedScript_ : previewEditor_->toPlainText();
    if (text.isEmpty()) return;
    const QString id = currentProfileId();
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Elasticsearch && openRestConsole_ && !id.isEmpty()) {
        const QString idx = objectSelect_->currentText().trimmed();
        const QString path = idx.isEmpty() ? QStringLiteral("/_bulk") : (QLatin1Char('/') + idx + QStringLiteral("/_bulk"));
        openRestConsole_(id, QStringLiteral("POST"), path, text);
        return;
    }
    if (openQueryDraft_) {
        const auto sc = scopeSelect_->currentData().value<quesail::CatalogNode>();
        openQueryDraft_(id, sc.database, text);
    }
}

void DataGeneratorPane::importGenerationConfig() {
    const QString path = QFileDialog::getOpenFileName(
        this, trText(QStringLiteral("导入数据生成配置")),
        quesail::ui::defaultOpenDirectory(this),
        trText(QStringLiteral("数据生成配置 (*.json)")));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("导入失败")), trText(QStringLiteral("无法读取配置文件。")));
        return;
    }
    const auto doc = QJsonDocument::fromJson(file.read(2 * 1024 * 1024));
    if (!doc.isObject()) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("导入失败")), trText(QStringLiteral("配置文件格式无效。")));
        return;
    }
    const auto spec = quesail::parseDocumentGenerationSpec(doc.object());
    if (!spec.targetObject.isEmpty())
        objectSelect_->setEditText(spec.targetObject);
    if (spec.targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        esCountInput_->setText(QString::number(spec.count));
        esSeedInput_->setText(QString::number(spec.seed));
        esBatchInput_->setText(QString::number(spec.batchSize));
        if (const int i = esIdStrategy_->findData(int(spec.idStrategy)); i >= 0) esIdStrategy_->setCurrentIndex(i);
        esIdPrefix_->setText(spec.idPrefix);
        if (const int i = esRefreshPolicy_->findData(spec.esRefreshPolicy); i >= 0) esRefreshPolicy_->setCurrentIndex(i);
        esRoutingField_->setText(spec.esRoutingField);
    } else if (spec.targetKind == quesail::DataGenerationTargetKind::MongoDb) {
        mongoCountInput_->setText(QString::number(spec.count));
        mongoSeedInput_->setText(QString::number(spec.seed));
        mongoBatchInput_->setText(QString::number(spec.batchSize));
        if (const int i = mongoIdStrategy_->findData(int(spec.idStrategy)); i >= 0) mongoIdStrategy_->setCurrentIndex(i);
        mongoIdPrefix_->setText(spec.idPrefix);
        mongoOrderedCheck_->setChecked(spec.mongoOrdered);
    }
    if (!spec.fields.isEmpty())
        populateDocumentFields(spec.fields);
    refreshLocalPreviewSnippet();
    statusLabel_->setText(quesail::trText(QStringLiteral("已导入生成配置：%1")).arg(QFileInfo(path).fileName()));
}

void DataGeneratorPane::exportGenerationConfig() {
    const auto spec = buildDocumentSpec(false);
    const QJsonObject json = quesail::serializeDocumentGenerationSpec(spec);
    const auto prof = resolveSelectedProfile(false).value_or(quesail::ConnectionProfile{});
    const auto ctx = quesail::ui::exportContext(prof, {}, {});
    const QString name = objectSelect_->currentText().trimmed().isEmpty()
        ? QStringLiteral("default")
        : objectSelect_->currentText().trimmed();
    const QString path = quesail::ui::chooseExportFile(
        this, trText(QStringLiteral("导出数据生成配置")), ctx,
        quesail::trText(QStringLiteral("数据生成配置-%1")).arg(name),
        trText(QStringLiteral("数据生成配置 (*.json)")));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(json).toJson(QJsonDocument::Indented)) == -1 ||
        !file.commit()) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("导出失败")), trText(QStringLiteral("无法写入配置文件。")));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出配置：%1")).arg(QFileInfo(path).fileName()));
}

QJsonObject DataGeneratorPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("profileId"), currentProfileId()},
        {QStringLiteral("database"), scopeSelect_->isVisible() ? scopeSelect_->currentText() : QString{}},
        {QStringLiteral("object"), objectSelect_->currentText().trimmed()},
        {QStringLiteral("spec"), quesail::serializeDocumentGenerationSpec(buildDocumentSpec(false))}
    };
}

void DataGeneratorPane::restoreView(const QJsonObject &state) {
    const QString pid = state.value(QLatin1String("profileId")).toString();
    quesail::CatalogNode node;
    node.database = state.value(QLatin1String("database")).toString();
    node.object = state.value(QLatin1String("object")).toString();
    configureTarget(pid, node);
}
