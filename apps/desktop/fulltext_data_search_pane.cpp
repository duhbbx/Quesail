// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "fulltext_data_search_pane.hpp"

#include "background_job.hpp"
#include "connection_categories.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/schema_data_compare.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace quesail::ui {

namespace {

using K = quesail::DatabaseKind;

struct NamespaceSupport {
    bool hasDatabase = false;
    bool hasSchema = false;
};

NamespaceSupport namespaceSupportFor(const quesail::ConnectionProfile &profile) {
    const K kind = profile.driver;
    if (quesail::isFileDatabase(kind) && kind != K::DuckDb)
        return {false, false};
    if (kind == K::DuckDb || kind == K::YashanDb || kind == K::MogDb ||
        kind == K::Oracle || kind == K::OceanBaseOracle || kind == K::Dameng) {
        return {false, true};
    }
    if (quesail::isMySqlFamily(kind) || quesail::isAnalyticalMySql(kind) ||
        kind == K::GreatSql || kind == K::GoldenDb || kind == K::TdSql ||
        kind == K::PolarDbMySql || kind == K::PolarDbX || kind == K::Impala) {
        return {true, false};
    }
    if (quesail::usesNativePostgres(kind) || quesail::usesPostgresDatabaseCatalogJdbc(kind) ||
        quesail::usesGaussCatalog(kind) || kind == K::SQLServer || kind == K::Db2 ||
        kind == K::Snowflake || kind == K::DatabricksSql || quesail::isTrinoFamily(kind) ||
        quesail::isInterSystems(kind) || quesail::usesSparkObjectDialect(kind) ||
        kind == K::CockroachDb || kind == K::YugabyteDb || kind == K::TimescaleDb) {
        return {true, !profile.http.enabled};
    }
    return {!quesail::usesSchemaAtConnection(kind), quesail::usesSchemaAtConnection(kind)};
}

QStringList extractDatabaseChoices(const QVector<quesail::CatalogNode> &nodes) {
    QStringList out;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        const bool isDb = (n.kind == QLatin1String("database") ||
                           n.kind == QLatin1String("redisDatabase") ||
                           n.kind == QLatin1String("vectorDatabase"));
        const QString val = n.database.trimmed().isEmpty() ? n.name.trimmed() : n.database.trimmed();
        if (isDb && !val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QStringList extractSchemaChoices(const QVector<quesail::CatalogNode> &nodes,
                                 const QString &databaseFilter,
                                 quesail::DatabaseKind driver) {
    QStringList out;
    const QString dbTrim = databaseFilter.trimmed();
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        if (n.kind != QLatin1String("schema"))
            continue;
        if (quesail::isSystemCatalogNode(driver, n))
            continue;
        if (!dbTrim.isEmpty() && !n.database.isEmpty() && n.database != dbTrim)
            continue;
        const QString val = n.schema.trimmed().isEmpty() ? n.name.trimmed() : n.schema.trimmed();
        if (!val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

quesail::CatalogNode makeScopeNode(const quesail::ConnectionProfile &profile,
                                   const QString &dbName,
                                   const QString &schemaName) {
    quesail::CatalogNode scope;
    const QString dbTrim = dbName.trimmed().isEmpty() ? profile.database.trimmed() : dbName.trimmed();
    const QString schTrim = schemaName.trimmed();
    scope.database = dbTrim;
    scope.schema = schTrim;
    if (!schTrim.isEmpty()) {
        scope.kind = QStringLiteral("schema");
        scope.name = schTrim;
    } else if (!dbTrim.isEmpty()) {
        scope.kind = QStringLiteral("database");
        scope.name = dbTrim;
    } else {
        scope.kind = QStringLiteral("connection");
        scope.name = profile.name;
    }
    return scope;
}

QString formatDisplayTable(const quesail::CatalogNode &node, bool includeSchema) {
    const QString obj = node.object.isEmpty() ? node.name : node.object;
    if (includeSchema && !node.schema.trimmed().isEmpty())
        return node.schema.trimmed() + QLatin1Char('.') + obj;
    return obj;
}

bool needsSilentCredentialsMissing(const quesail::ConnectionProfile &base) {
    if (quesail::isFileDatabase(base.driver))
        return false;
    quesail::ConnectionProfile p = base;
    quesail::useSessionCredentialsOnly(p);
    if (quesail::hasRememberedSecrets(p) && !p.secretsLoaded)
        quesail::loadConnectionSecrets(p);
    const bool missingDb = p.password.isEmpty() &&
                           p.credentialSource != quesail::CredentialSource::Passwordless &&
                           !quesail::usesExternalDatabaseAuth(p);
    const bool missingSsh = p.ssh.enabled && p.ssh.password.isEmpty() &&
                            (p.ssh.authentication == quesail::SshAuthentication::Password ||
                             p.ssh.authentication == quesail::SshAuthentication::PasswordAndKey);
    return missingDb || missingSsh || p.credentialSource == quesail::CredentialSource::LocalDocker;
}

} // namespace

FullTextDataSearchPane::FullTextDataSearchPane(
    const QVector<quesail::ConnectionProfile> &profiles,
    ResolveProfile resolveProfile,
    CachedNamespaces cachedNamespaces,
    const QString &initialProfileId,
    const QString &initialDatabase,
    const QString &initialSchema,
    QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      resolveProfile_(std::move(resolveProfile)),
      cachedNamespaces_(std::move(cachedNamespaces)) {
    setObjectName(QStringLiteral("fullTextDataSearchPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Scope bar: connection | database dropdown | schema dropdown | refresh
    auto *scopeRow = new QHBoxLayout;
    scopeRow->setSpacing(6);
    auto *connLabel = new QLabel(quesail::trText(QStringLiteral("连接")), this);
    connectionSelect_ = new Select(this);
    connectionSelect_->setObjectName(QStringLiteral("ftdsConnection"));
    connectionSelect_->setSearchMode(Select::SearchMode::Always);
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const auto &p = profiles_.at(i);
        if (quesail::isNonDatabaseConnection(p.driver))
            continue;
        connectionSelect_->addItem(connectionListIcon(p.driver), p.name, p.id);
    }

    databaseLabel_ = new QLabel(quesail::trText(QStringLiteral("数据库")), this);
    databaseSelect_ = new Select(this);
    databaseSelect_->setObjectName(QStringLiteral("ftdsDatabase"));
    databaseSelect_->setSearchMode(Select::SearchMode::Always);
    databaseSelect_->setMinimumWidth(140);
    databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});

    schemaLabel_ = new QLabel(quesail::trText(QStringLiteral("Schema")), this);
    schemaSelect_ = new Select(this);
    schemaSelect_->setObjectName(QStringLiteral("ftdsSchema"));
    schemaSelect_->setSearchMode(Select::SearchMode::Always);
    schemaSelect_->setMinimumWidth(140);
    schemaSelect_->addItem(quesail::trText(QStringLiteral("全部 Schema")), QString{});

    loadTablesBtn_ = new Button(quesail::trText(QStringLiteral("刷新表列表")),
                                QStringLiteral("ftdsLoadTables"), QuickActionIcon::Refresh, this);

    scopeRow->addWidget(connLabel);
    scopeRow->addWidget(connectionSelect_, 2);
    scopeRow->addWidget(databaseLabel_);
    scopeRow->addWidget(databaseSelect_, 1);
    scopeRow->addWidget(schemaLabel_);
    scopeRow->addWidget(schemaSelect_, 1);
    scopeRow->addWidget(loadTablesBtn_);
    root->addLayout(scopeRow);

    // Query options bar
    auto *queryRow = new QHBoxLayout;
    queryRow->setSpacing(6);
    queryInput_ = new TextInput(this);
    queryInput_->setObjectName(QStringLiteral("ftdsQueryInput"));
    queryInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入要检索的订单号、关键词或数值")));
    queryInput_->setClearButtonEnabled(true);

    matchModeSelect_ = new Select(this);
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("包含")), int(quesail::DatabaseSearchMode::Contains));
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("开头匹配")), int(quesail::DatabaseSearchMode::StartsWith));
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("完全匹配")), int(quesail::DatabaseSearchMode::Exact));

    columnScopeSelect_ = new Select(this);
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("文本与数值列")), int(quesail::FullTextColumnScope::TextAndNumeric));
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("仅文本列")), int(quesail::FullTextColumnScope::TextOnly));
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("全部标量列")), int(quesail::FullTextColumnScope::AllScalar));

    caseSensitiveCheck_ = new CheckBox(quesail::trText(QStringLiteral("区分大小写")), this);
    perTableLimit_ = new NumberInput(this);
    perTableLimit_->setRange(1, 200);
    perTableLimit_->setValue(20);
    perTableLimit_->setSuffix(quesail::trText(QStringLiteral(" 行/表")));

    searchBtn_ = new PushButton(quesail::trText(QStringLiteral("开始检索")), this);
    searchBtn_->setObjectName(QStringLiteral("ftdsStartSearch"));
    searchBtn_->setProperty("primary", true);
    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")), QStringLiteral("ftdsStop"), QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);

    queryRow->addWidget(queryInput_, 3);
    queryRow->addWidget(matchModeSelect_);
    queryRow->addWidget(columnScopeSelect_);
    queryRow->addWidget(caseSensitiveCheck_);
    queryRow->addWidget(perTableLimit_);
    queryRow->addWidget(searchBtn_);
    queryRow->addWidget(stopBtn_);
    root->addLayout(queryRow);

    // Body splitter: table checklist | results tree
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto *left = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(left);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(6);
    tableFilterInput_ = new TextInput(left);
    tableFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选表名")));
    tableFilterInput_->setClearButtonEnabled(true);
    leftLay->addWidget(tableFilterInput_);

    tableList_ = new QTreeWidget(left);
    tableList_->setObjectName(QStringLiteral("ftdsTableList"));
    tableList_->setRootIsDecorated(false);
    tableList_->setUniformRowHeights(true);
    tableList_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("待检索表"))});
    leftLay->addWidget(tableList_, 1);

    auto *selBtns = new QHBoxLayout;
    selectAllBtn_ = new Button(quesail::trText(QStringLiteral("全选")), QStringLiteral("ftdsSelectAll"), QuickActionIcon::Check, left);
    clearAllBtn_ = new Button(quesail::trText(QStringLiteral("清空")), QStringLiteral("ftdsClearAll"), QuickActionIcon::Erase, left);
    selBtns->addWidget(selectAllBtn_);
    selBtns->addWidget(clearAllBtn_);
    selBtns->addStretch(1);
    leftLay->addLayout(selBtns);
    splitter->addWidget(left);

    resultsTree_ = new QTreeWidget(splitter);
    resultsTree_->setObjectName(QStringLiteral("ftdsResultsTree"));
    resultsTree_->setRootIsDecorated(false);
    resultsTree_->setAlternatingRowColors(true);
    resultsTree_->setUniformRowHeights(true);
    resultsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表")),
        quesail::trText(QStringLiteral("匹配列")),
        quesail::trText(QStringLiteral("命中值")),
        quesail::trText(QStringLiteral("行摘要"))
    });
    resultsTree_->header()->setStretchLastSection(true);
    resultsTree_->header()->resizeSection(0, 160);
    resultsTree_->header()->resizeSection(1, 110);
    resultsTree_->header()->resizeSection(2, 180);
    splitter->addWidget(resultsTree_);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 5);
    root->addWidget(splitter, 1);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    progressBar_->hide();
    root->addWidget(progressBar_);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("正在准备检索范围")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    footer->addWidget(statusLabel_, 1);
    openRowBtn_ = new Button(quesail::trText(QStringLiteral("定位到表数据")), QStringLiteral("ftdsOpenRow"), QuickActionIcon::Locate, this);
    openSqlBtn_ = new Button(quesail::trText(QStringLiteral("打开预览 SQL")), QStringLiteral("ftdsOpenSql"), QuickActionIcon::Query, this);
    openRowBtn_->setEnabled(false);
    openSqlBtn_->setEnabled(false);
    footer->addWidget(openRowBtn_);
    footer->addWidget(openSqlBtn_);
    root->addLayout(footer);

    connect(connectionSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!initializing_)
            onConnectionChanged();
    });
    connect(databaseSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!initializing_)
            onDatabaseChanged();
    });
    connect(schemaSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!initializing_)
            onSchemaChanged();
    });
    connect(loadTablesBtn_, &QToolButton::clicked, this, [this] { triggerScopeRefresh(); });
    connect(tableFilterInput_, &QLineEdit::textChanged, this, [this] { filterTableChecklist(); });
    connect(selectAllBtn_, &QToolButton::clicked, this, [this] { setAllTablesChecked(true); });
    connect(clearAllBtn_, &QToolButton::clicked, this, [this] { setAllTablesChecked(false); });
    connect(searchBtn_, &QPushButton::clicked, this, [this] { startSearchAsync(); });
    connect(queryInput_, &QLineEdit::returnPressed, searchBtn_, &QPushButton::click);
    connect(stopBtn_, &QToolButton::clicked, this, [this] { stopSearch(); });
    connect(resultsTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
        const bool ok = cur != nullptr;
        openRowBtn_->setEnabled(ok);
        openSqlBtn_->setEnabled(ok);
    });
    connect(resultsTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *, int) { openSelectedMatch(false); });
    connect(openRowBtn_, &QToolButton::clicked, this, [this] { openSelectedMatch(false); });
    connect(openSqlBtn_, &QToolButton::clicked, this, [this] { openSelectedMatch(true); });

    setInitialScope(initialProfileId, initialDatabase, initialSchema);
    initializing_ = false;
    QPointer<FullTextDataSearchPane> self(this);
    QTimer::singleShot(0, this, [self] {
        if (!self)
            return;
        self->startMetaLoad(MetaTask::NamespacesAndTables, self->currentDatabase(), self->currentSchema());
    });
}

FullTextDataSearchPane::~FullTextDataSearchPane() {
    cancelMetaLoad();
    stopSearch();
    if (searchThread_ && searchThread_->isRunning())
        searchThread_->wait(5000);
    if (metaThread_ && metaThread_->isRunning())
        metaThread_->wait(5000);
}

QJsonObject FullTextDataSearchPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("fullTextDataSearch")},
        {QStringLiteral("profileId"), currentProfileId()},
        {QStringLiteral("database"), currentDatabase()},
        {QStringLiteral("schema"), currentSchema()},
        {QStringLiteral("query"), queryInput_ ? queryInput_->text() : QString{}}
    };
}

void FullTextDataSearchPane::setInitialScope(const QString &initialProfileId,
                                             const QString &initialDatabase,
                                             const QString &initialSchema) {
    const QSignalBlocker blocker(connectionSelect_);
    if (!initialProfileId.isEmpty()) {
        const int idx = connectionSelect_->findData(initialProfileId);
        if (idx >= 0)
            connectionSelect_->setCurrentIndex(idx);
    }
    updateNamespaceControls();
    bool ok = false;
    const auto p = currentProfile(&ok);
    const QString dbVal = (!initialDatabase.isEmpty())
                              ? initialDatabase
                              : (ok && hasDatabase_ ? p.database.trimmed() : QString{});
    seedNamespacesFromCache(currentProfileId(), dbVal, initialSchema);
    syncWorkspaceIdentity();
}

void FullTextDataSearchPane::triggerScopeRefresh() {
    startMetaLoad(MetaTask::NamespacesAndTables, currentDatabase(), currentSchema());
}

QString FullTextDataSearchPane::currentProfileId() const {
    return connectionSelect_ ? connectionSelect_->currentData().toString() : QString{};
}

QString FullTextDataSearchPane::currentDatabase() const {
    return (hasDatabase_ && databaseSelect_) ? databaseSelect_->currentData().toString().trimmed() : QString{};
}

QString FullTextDataSearchPane::currentSchema() const {
    return (hasSchema_ && schemaSelect_) ? schemaSelect_->currentData().toString().trimmed() : QString{};
}

int FullTextDataSearchPane::loadedTableCount() const {
    return int(loadedTables_.size());
}

QStringList FullTextDataSearchPane::databaseOptions() const {
    QStringList out;
    if (!databaseSelect_)
        return out;
    for (int i = 0; i < databaseSelect_->count(); ++i)
        out.append(databaseSelect_->itemData(i).toString());
    return out;
}

QStringList FullTextDataSearchPane::schemaOptions() const {
    QStringList out;
    if (!schemaSelect_)
        return out;
    for (int i = 0; i < schemaSelect_->count(); ++i)
        out.append(schemaSelect_->itemData(i).toString());
    return out;
}

QStringList FullTextDataSearchPane::loadedTableNames() const {
    QStringList out;
    for (int i = 0; i < int(loadedTables_.size()); ++i)
        out.append(loadedTables_.at(i).object);
    return out;
}

quesail::ConnectionProfile FullTextDataSearchPane::currentProfile(bool *ok) const {
    const QString id = currentProfileId();
    for (int i = 0; i < int(profiles_.size()); ++i) {
        if (profiles_.at(i).id == id) {
            if (ok) *ok = true;
            return profiles_.at(i);
        }
    }
    if (ok) *ok = false;
    return {};
}

std::optional<quesail::ConnectionProfile>
FullTextDataSearchPane::resolveAuthenticatedProfile(const quesail::ConnectionProfile &base) {
    if (resolveProfile_ && !quesail::isFileDatabase(base.driver)) {
        if (needsSilentCredentialsMissing(base)) {
            return resolveProfile_(base.id);
        }
        quesail::ConnectionProfile copy = base;
        quesail::useSessionCredentialsOnly(copy);
        if (quesail::hasRememberedSecrets(copy) && !copy.secretsLoaded)
            quesail::loadConnectionSecrets(copy);
        if (!copy.password.isEmpty() || copy.credentialSource == quesail::CredentialSource::Passwordless ||
            quesail::usesExternalDatabaseAuth(copy)) {
            return copy;
        }
        return resolveProfile_(base.id);
    }
    return base;
}

void FullTextDataSearchPane::updateNamespaceControls() {
    bool ok = false;
    const auto p = currentProfile(&ok);
    const NamespaceSupport sup = ok ? namespaceSupportFor(p) : NamespaceSupport{false, false};
    hasDatabase_ = sup.hasDatabase;
    hasSchema_ = sup.hasSchema;
    databaseLabel_->setVisible(hasDatabase_);
    databaseSelect_->setVisible(hasDatabase_);
    schemaLabel_->setVisible(hasSchema_);
    schemaSelect_->setVisible(hasSchema_);
}

void FullTextDataSearchPane::populateSelect(Select *select,
                                            const QString &allLabel,
                                            const QStringList &items,
                                            const QString &selectedValue) {
    if (!select)
        return;
    const QSignalBlocker blocker(select);
    select->clear();
    select->addItem(allLabel, QString{});
    QStringList sorted = items;
    if (!selectedValue.trimmed().isEmpty() && !sorted.contains(selectedValue.trimmed()))
        sorted.prepend(selectedValue.trimmed());
    for (int i = 0; i < int(sorted.size()); ++i) {
        const QString v = sorted.at(i).trimmed();
        if (!v.isEmpty())
            select->addItem(v, v);
    }
    const int idx = select->findData(selectedValue.trimmed());
    select->setCurrentIndex(idx >= 0 ? idx : 0);
}

void FullTextDataSearchPane::seedNamespacesFromCache(const QString &profileId,
                                                     const QString &preferredDb,
                                                     const QString &preferredSchema) {
    bool ok = false;
    const auto p = currentProfile(&ok);
    const QVector<quesail::CatalogNode> cached =
        (cachedNamespaces_ && !profileId.isEmpty()) ? cachedNamespaces_(profileId) : QVector<quesail::CatalogNode>{};
    if (hasDatabase_) {
        QStringList dbs = extractDatabaseChoices(cached);
        if (!p.database.trimmed().isEmpty() && !dbs.contains(p.database.trimmed()))
            dbs.append(p.database.trimmed());
        std::sort(dbs.begin(), dbs.end(), [](const QString &a, const QString &b) {
            return a.compare(b, Qt::CaseInsensitive) < 0;
        });
        populateSelect(databaseSelect_, quesail::trText(QStringLiteral("全部数据库")), dbs, preferredDb);
    } else {
        populateSelect(databaseSelect_, quesail::trText(QStringLiteral("全部数据库")), {}, {});
    }
    if (hasSchema_) {
        const QStringList schemas = extractSchemaChoices(cached, currentDatabase(), p.driver);
        populateSelect(schemaSelect_, quesail::trText(QStringLiteral("全部 Schema")), schemas, preferredSchema);
    } else {
        populateSelect(schemaSelect_, quesail::trText(QStringLiteral("全部 Schema")), {}, {});
    }
}

void FullTextDataSearchPane::syncWorkspaceIdentity() {
    profileId = currentProfileId();
    database = currentDatabase();
}

void FullTextDataSearchPane::onConnectionChanged() {
    cancelMetaLoad();
    loadedTables_.clear();
    tableList_->clear();
    updateNamespaceControls();
    bool ok = false;
    const auto p = currentProfile(&ok);
    const QString defaultDb = (ok && hasDatabase_) ? p.database.trimmed() : QString{};
    seedNamespacesFromCache(currentProfileId(), defaultDb, {});
    syncWorkspaceIdentity();
    startMetaLoad(MetaTask::NamespacesAndTables, currentDatabase(), currentSchema());
}

void FullTextDataSearchPane::onDatabaseChanged() {
    cancelMetaLoad();
    loadedTables_.clear();
    tableList_->clear();
    syncWorkspaceIdentity();
    if (hasSchema_) {
        bool ok = false;
        const auto p = currentProfile(&ok);
        const QVector<quesail::CatalogNode> cached =
            (cachedNamespaces_ && !profileId.isEmpty()) ? cachedNamespaces_(profileId) : QVector<quesail::CatalogNode>{};
        const QStringList schemas = extractSchemaChoices(cached, currentDatabase(), p.driver);
        populateSelect(schemaSelect_, quesail::trText(QStringLiteral("全部 Schema")), schemas, {});
        startMetaLoad(MetaTask::SchemasAndTables, currentDatabase(), currentSchema());
    } else {
        startMetaLoad(MetaTask::TablesOnly, currentDatabase(), {});
    }
}

void FullTextDataSearchPane::onSchemaChanged() {
    cancelMetaLoad();
    loadedTables_.clear();
    tableList_->clear();
    syncWorkspaceIdentity();
    startMetaLoad(MetaTask::TablesOnly, currentDatabase(), currentSchema());
}

void FullTextDataSearchPane::cancelMetaLoad() {
    ++metaSeq_;
    if (metaCancel_)
        metaCancel_->store(true);
}

void FullTextDataSearchPane::stopSearch() {
    ++searchSeq_;
    if (searchCancel_)
        searchCancel_->store(true);
}

void FullTextDataSearchPane::setMetaBusy(bool busy) {
    metaBusy_ = busy;
    loadTablesBtn_->setEnabled(!busy && !searchBusy_);
    if (!searchBusy_) {
        progressBar_->setVisible(busy);
        if (busy)
            progressBar_->setRange(0, 0);
        else
            progressBar_->setRange(0, 100);
    }
}

void FullTextDataSearchPane::setSearchBusy(bool busy) {
    searchBusy_ = busy;
    searchBtn_->setEnabled(!busy);
    loadTablesBtn_->setEnabled(!busy && !metaBusy_);
    stopBtn_->setEnabled(busy);
    progressBar_->setVisible(busy || metaBusy_);
    if (busy) {
        progressBar_->setRange(0, 100);
        progressBar_->setValue(0);
    }
}

void FullTextDataSearchPane::startMetaLoad(MetaTask task,
                                           const QString &preferredDb,
                                           const QString &preferredSchema) {
    if (searchBusy_)
        return;
    bool ok = false;
    const quesail::ConnectionProfile base = currentProfile(&ok);
    if (!ok) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请先选择数据库连接")));
        return;
    }
    const auto authedOpt = resolveAuthenticatedProfile(base);
    if (!authedOpt) {
        statusLabel_->setText(quesail::trText(QStringLiteral("未完成连接认证，可点击刷新重试")));
        return;
    }
    quesail::ConnectionProfile workProfile = *authedOpt;
    const QString profId = workProfile.id;
    const bool wantDatabases = (task == MetaTask::NamespacesAndTables) && hasDatabase_;
    const bool wantSchemas = (task == MetaTask::NamespacesAndTables || task == MetaTask::SchemasAndTables) && hasSchema_;
    const QString targetDb = hasDatabase_ ? preferredDb.trimmed() : QString{};
    const QString targetSchema = hasSchema_ ? preferredSchema.trimmed() : QString{};

    cancelMetaLoad();
    const quint64 mySeq = metaSeq_;
    metaCancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = metaCancel_;
    setMetaBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在加载数据库、Schema 与表列表")));

    struct MetaOutcome {
        bool hasDbResult = false;
        bool hasSchemaResult = false;
        QStringList databases;
        QStringList schemas;
        QVector<quesail::CatalogNode> tables;
        QString error;
        bool cancelled = false;
    };
    auto outcome = std::make_shared<MetaOutcome>();
    QPointer<FullTextDataSearchPane> self(this);

    auto *thread = quesail::ui::createGuardedThread(
        "fulltext_search_meta",
        [workProfile, wantDatabases, wantSchemas, targetDb, targetSchema, cancel, outcome]() mutable {
            workProfile.advanced.initialSql.clear();
            if (quesail::isFileDatabase(workProfile.driver))
                workProfile.readOnly = true;

            QString effectiveDb = targetDb.isEmpty() ? workProfile.database.trimmed() : targetDb;
            quesail::CatalogNode initialScope = makeScopeNode(workProfile, effectiveDb, targetSchema);
            quesail::ConnectionProfile dbProfile = quesail::scopeDatabase(workProfile, initialScope);
            auto db = quesail::connectDatabase(dbProfile);
            if (!db || cancel->load()) {
                outcome->cancelled = cancel->load();
                return;
            }

            if (wantDatabases) {
                quesail::CatalogNode root;
                root.kind = QStringLiteral("connection");
                root.database = dbProfile.database;
                root.name = dbProfile.name;
                const auto rootCat = quesail::loadCatalog(*db, dbProfile, root, cancel);
                if (cancel->load()) {
                    outcome->cancelled = true;
                    return;
                }
                if (rootCat.error.isEmpty()) {
                    outcome->databases = extractDatabaseChoices(rootCat.nodes);
                    if (!dbProfile.database.trimmed().isEmpty() &&
                        !outcome->databases.contains(dbProfile.database.trimmed())) {
                        outcome->databases.append(dbProfile.database.trimmed());
                    }
                    std::sort(outcome->databases.begin(), outcome->databases.end(),
                              [](const QString &a, const QString &b) {
                                  return a.compare(b, Qt::CaseInsensitive) < 0;
                              });
                    outcome->hasDbResult = true;
                }
            }

            if (wantSchemas && !cancel->load()) {
                quesail::CatalogNode schemaParent;
                if (!effectiveDb.isEmpty() && !quesail::isFileDatabase(dbProfile.driver)) {
                    schemaParent.kind = QStringLiteral("database");
                    schemaParent.database = effectiveDb;
                    schemaParent.name = effectiveDb;
                } else {
                    schemaParent.kind = QStringLiteral("connection");
                    schemaParent.database = dbProfile.database;
                    schemaParent.name = dbProfile.name;
                }
                const auto schemaCat = quesail::loadCatalog(*db, dbProfile, schemaParent, cancel);
                if (cancel->load()) {
                    outcome->cancelled = true;
                    return;
                }
                if (schemaCat.error.isEmpty()) {
                    outcome->schemas = extractSchemaChoices(schemaCat.nodes, effectiveDb, dbProfile.driver);
                    outcome->hasSchemaResult = true;
                }
            }

            if (cancel->load()) {
                outcome->cancelled = true;
                return;
            }

            const quesail::CatalogNode tableScope = makeScopeNode(dbProfile, effectiveDb, targetSchema);
            outcome->tables = quesail::collectScopeTables(*db, dbProfile, tableScope, cancel);
            if (cancel->load()) {
                outcome->cancelled = true;
                return;
            }
            if (outcome->tables.isEmpty() && targetSchema.isEmpty()) {
                const QStringList fallback = db->tables();
                for (int i = 0; i < int(fallback.size()); ++i) {
                    const QString t = fallback.at(i).trimmed();
                    if (t.isEmpty())
                        continue;
                    quesail::CatalogNode node;
                    node.kind = QStringLiteral("table");
                    node.database = dbProfile.database;
                    node.object = t;
                    node.name = t;
                    outcome->tables.append(node);
                }
            }
        },
        [outcome](const QString &err) { outcome->error = err; });

    metaThread_ = thread;
    connect(thread, &QThread::finished, this, [self, mySeq, profId, targetDb, targetSchema, outcome] {
        if (!self || self->metaSeq_ != mySeq)
            return;
        self->setMetaBusy(false);
        if (self->currentProfileId() != profId || outcome->cancelled)
            return;
        if (outcome->hasDbResult) {
            self->populateSelect(self->databaseSelect_,
                                 quesail::trText(QStringLiteral("全部数据库")),
                                 outcome->databases, targetDb);
        }
        if (outcome->hasSchemaResult) {
            self->populateSelect(self->schemaSelect_,
                                 quesail::trText(QStringLiteral("全部 Schema")),
                                 outcome->schemas, targetSchema);
        }
        if (!outcome->error.isEmpty()) {
            self->statusLabel_->setText(quesail::trText(QStringLiteral("加载表列表失败：%1")).arg(outcome->error));
            return;
        }
        self->loadedTables_ = outcome->tables;
        self->rebuildTableChecklist();
        self->syncWorkspaceIdentity();
        self->statusLabel_->setText(quesail::trText(QStringLiteral("已加载 %1 张表")).arg(int(self->loadedTables_.size())));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void FullTextDataSearchPane::rebuildTableChecklist() {
    tableList_->clear();
    const bool showSchemaPrefix = currentSchema().isEmpty();
    for (int i = 0; i < int(loadedTables_.size()); ++i) {
        const auto &node = loadedTables_.at(i);
        auto *item = new QTreeWidgetItem(tableList_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, Qt::Checked);
        item->setData(0, Qt::UserRole, i);
        item->setText(0, formatDisplayTable(node, showSchemaPrefix));
    }
    filterTableChecklist();
}

void FullTextDataSearchPane::filterTableChecklist() {
    const QString f = tableFilterInput_->text().trimmed();
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        item->setHidden(!f.isEmpty() && !item->text(0).contains(f, Qt::CaseInsensitive));
    }
}

void FullTextDataSearchPane::setAllTablesChecked(bool checked) {
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        if (item && !item->isHidden())
            item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
    }
}

QVector<quesail::CatalogNode> FullTextDataSearchPane::selectedTableNodes() const {
    QVector<quesail::CatalogNode> out;
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        if (!item || item->checkState(0) != Qt::Checked)
            continue;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx >= 0 && idx < int(loadedTables_.size()))
            out.append(loadedTables_.at(idx));
    }
    return out;
}

void FullTextDataSearchPane::startSearchAsync() {
    if (searchBusy_)
        return;
    const QString query = queryInput_->text().trimmed();
    if (query.isEmpty())
        return;
    bool ok = false;
    const quesail::ConnectionProfile base = currentProfile(&ok);
    if (!ok)
        return;
    const auto authedOpt = resolveAuthenticatedProfile(base);
    if (!authedOpt) {
        statusLabel_->setText(quesail::trText(QStringLiteral("未完成连接认证，请重试")));
        return;
    }
    const quesail::ConnectionProfile profile = *authedOpt;

    quesail::FullTextDataSearchOptions opts;
    opts.database = currentDatabase();
    opts.schema = currentSchema();
    opts.targetNodes = selectedTableNodes();
    opts.query = query;
    opts.mode = static_cast<quesail::DatabaseSearchMode>(matchModeSelect_->currentData().toInt());
    opts.columnScope = static_cast<quesail::FullTextColumnScope>(columnScopeSelect_->currentData().toInt());
    opts.caseSensitive = caseSensitiveCheck_->isChecked();
    opts.maxMatchesPerTable = perTableLimit_->value();

    cancelMetaLoad();
    stopSearch();
    const quint64 mySeq = searchSeq_;
    searchCancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = searchCancel_;
    matches_.clear();
    resultsTree_->clear();
    openRowBtn_->setEnabled(false);
    openSqlBtn_->setEnabled(false);
    setSearchBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在检索")));

    auto outcome = std::make_shared<quesail::FullTextDataSearchResult>();
    QPointer<FullTextDataSearchPane> self(this);

    auto *thread = quesail::ui::createGuardedThread(
        "fulltext_search_run",
        [self, mySeq, profile, opts, cancel, outcome] {
            *outcome = quesail::runFullTextDataSearch(
                profile, opts, cancel,
                [self, mySeq](int done, int total, const QString &tableName) {
                    if (!self)
                        return;
                    QMetaObject::invokeMethod(self, [self, mySeq, done, total, tableName] {
                        if (!self || self->searchSeq_ != mySeq)
                            return;
                        const int pct = total > 0 ? (done * 100 / total) : 0;
                        self->progressBar_->setValue(pct);
                        if (!tableName.isEmpty()) {
                            self->statusLabel_->setText(
                                quesail::trText(QStringLiteral("正在扫描 %1 (%2/%3)"))
                                    .arg(tableName).arg(done + 1).arg(total));
                        }
                    }, Qt::QueuedConnection);
                },
                [self, mySeq](const quesail::FullTextDataMatch &hit) {
                    if (!self)
                        return;
                    QMetaObject::invokeMethod(self, [self, mySeq, hit] {
                        if (!self || self->searchSeq_ != mySeq)
                            return;
                        const int idx = int(self->matches_.size());
                        self->matches_.append(hit);
                        auto *item = new QTreeWidgetItem(self->resultsTree_);
                        item->setData(0, Qt::UserRole, idx);
                        item->setText(0, formatDisplayTable(hit.table, true));
                        item->setText(1, hit.matchedColumn);
                        item->setText(2, hit.matchedValue);
                        item->setText(3, hit.rowSummary);
                    }, Qt::QueuedConnection);
                });
        },
        [outcome](const QString &err) { outcome->warnings.append(err); });

    searchThread_ = thread;
    connect(thread, &QThread::finished, this, [self, mySeq, outcome] {
        if (!self || self->searchSeq_ != mySeq)
            return;
        self->setSearchBusy(false);
        self->statusLabel_->setText(
            quesail::trText(QStringLiteral("已扫描 %1 张表 · 命中 %2 张表 · %3 条记录%4%5"))
                .arg(outcome->tablesScanned)
                .arg(outcome->tablesMatched)
                .arg(int(outcome->matches.size()))
                .arg(outcome->cancelled ? quesail::trText(QStringLiteral("（已停止）")) : QString{})
                .arg(outcome->truncated ? quesail::trText(QStringLiteral("（已截断）")) : QString{}));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void FullTextDataSearchPane::openSelectedMatch(bool openSql) {
    auto *item = resultsTree_->currentItem();
    if (!item)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= int(matches_.size()))
        return;
    const auto &hit = matches_.at(idx);
    const QString pid = currentProfileId();
    if (openSql) {
        emit openPreviewSqlRequested(pid, hit.table.database, hit.table.schema, hit.previewSql);
    } else {
        emit openTableRowRequested(pid, hit.table, hit.matchedColumn, hit.filterValue);
    }
}

} // namespace quesail::ui
