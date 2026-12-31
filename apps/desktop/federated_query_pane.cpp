#include "federated_query_pane.hpp"
#include "task_tracker.hpp"
#include "quesail/i18n.hpp"
#include "chart_view_widget.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "result_model.hpp"
#include "quesail/database.hpp"
#include "quesail/federated_query.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"

#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <variant>

namespace {

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

constexpr int kMaxFederatedBindings = 64;
constexpr int kMaxFederatedSources = 16;

bool isSupportedFederatedDriver(quesail::DatabaseKind driver) {
    return driver == quesail::DatabaseKind::SQLite ||
           driver == quesail::DatabaseKind::PostgreSQL ||
           driver == quesail::DatabaseKind::MySQL ||
           driver == quesail::DatabaseKind::MariaDB;
}

QString formatDiagnostics(const sc::SourceBuffer *source, const std::vector<sc::Diagnostic> &items) {
    QStringList lines;
    lines.reserve(static_cast<int>(items.size()));
    for (const auto &item : items) {
        if (source) {
            const auto pos = source->position(item.range.begin);
            lines << QStringLiteral("%1:%2: %3")
                         .arg(pos.line)
                         .arg(pos.byteColumn)
                         .arg(QString::fromStdString(item.message));
        } else {
            lines << QString::fromStdString(item.message);
        }
    }
    return lines.join(QLatin1Char('\n'));
}

sc::TableDefinition inspectSqliteTable(quesail::Database &database, const QString &sourceAlias,
                                       const QString &schema, const QString &tableName,
                                       const quesail::Cancellation &cancel) {
    if (schema != QLatin1String("main"))
        throw std::runtime_error("SQLite 联邦源表仅支持 main Schema");

    const auto identity = database.executeBound(
        QStringLiteral("SELECT name,type FROM pragma_table_list(?1) WHERE schema='main' AND name=?1"),
        {tableName}, {2, 65536, 4096}, cancel);
    if (!identity.error.isEmpty())
        throw std::runtime_error(identity.error.toStdString());
    if (identity.rows.size() != 1 ||
        identity.rows.front().value(1).toString() != QLatin1String("table") ||
        tableName.startsWith(QLatin1String("sqlite_"), Qt::CaseInsensitive)) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("SQLite 联邦源表 %1.%2.%3 必须是 main 中的普通表"))
                .arg(sourceAlias, schema, tableName)
                .toStdString());
    }

    const auto columns = database.executeBound(
        QStringLiteral("SELECT name,type FROM pragma_table_xinfo(?1,'main') WHERE hidden<>1 ORDER BY cid LIMIT 513"),
        {tableName}, {513, 2 * 1024 * 1024, 4096}, cancel);
    if (!columns.error.isEmpty())
        throw std::runtime_error(columns.error.toStdString());
    if (columns.rows.isEmpty() || columns.rows.size() > 512 || columns.truncated || columns.cellTruncated) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("SQLite 表 %1.%2 元数据不完整或超出列数限制"))
                .arg(schema, tableName)
                .toStdString());
    }

    sc::TableDefinition definition;
    definition.database = sourceAlias.toStdString();
    definition.schema = schema.toStdString();
    definition.name = tableName.toStdString();

    const auto integer = std::make_shared<const sc::SqlType>(
        *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "BIGINT"));
    const auto flag = std::make_shared<const sc::SqlType>(
        *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "BOOLEAN"));
    const auto text = std::make_shared<const sc::SqlType>(
        *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "TEXT"));

    for (const auto &row : columns.rows) {
        sc::ColumnDefinition column;
        column.name = row.value(0).toString().toStdString();
        const auto declaration = row.value(1).toString().trimmed().toUpper();
        if (declaration == QLatin1String("BOOLEAN") || declaration == QLatin1String("BOOL")) {
            column.type = sc::ValueType::Boolean;
            column.sqlType = flag;
        } else if (declaration.contains(QLatin1String("INT"))) {
            column.type = sc::ValueType::Integer;
            column.sqlType = integer;
        } else if (declaration.contains(QLatin1String("CHAR")) ||
                   declaration.contains(QLatin1String("CLOB")) ||
                   declaration.contains(QLatin1String("TEXT"))) {
            column.type = sc::ValueType::String;
            column.sqlType = text;
        }
        definition.columns.push_back(std::move(column));
    }
    return definition;
}

sc::TableDefinition inspectServerTable(quesail::Database &database, quesail::DatabaseKind driver,
                                       const QString &sourceAlias, const QString &schema,
                                       const QString &tableName, const quesail::Cancellation &cancel) {
    const bool pg = driver == quesail::DatabaseKind::PostgreSQL;
    const QString sql = pg
        ? QStringLiteral(
              "SELECT a.attname,pg_catalog.format_type(a.atttypid,a.atttypmod) "
              "FROM pg_catalog.pg_attribute a "
              "JOIN pg_catalog.pg_class c ON a.attrelid=c.oid "
              "JOIN pg_catalog.pg_namespace n ON c.relnamespace=n.oid "
              "WHERE n.nspname=$1 AND c.relname=$2 AND c.relkind IN ('r','p') "
              "AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum LIMIT 513")
        : QStringLiteral(
              "SELECT c.COLUMN_NAME,c.COLUMN_TYPE FROM information_schema.COLUMNS c "
              "JOIN information_schema.TABLES t ON BINARY t.TABLE_SCHEMA=BINARY c.TABLE_SCHEMA "
              "AND BINARY t.TABLE_NAME=BINARY c.TABLE_NAME "
              "WHERE BINARY c.TABLE_SCHEMA=BINARY ? AND BINARY c.TABLE_NAME=BINARY ? "
              "AND t.TABLE_TYPE='BASE TABLE' AND t.ENGINE='InnoDB' "
              "ORDER BY c.ORDINAL_POSITION LIMIT 513");

    const auto columns = database.executeBound(sql, {schema, tableName}, {513, 2 * 1024 * 1024, 4096}, cancel);
    if (!columns.error.isEmpty())
        throw std::runtime_error(columns.error.toStdString());
    if (columns.rows.isEmpty() || columns.rows.size() > 512 || columns.truncated || columns.cellTruncated) {
        throw std::runtime_error(pg ? "PostgreSQL 联邦源表元数据不存在或超出列数限制"
                                    : "MySQL/MariaDB 联邦源表需要可见的 InnoDB 基表且在列数限制内");
    }

    sc::TableDefinition definition;
    definition.database = sourceAlias.toStdString();
    definition.schema = schema.toStdString();
    definition.name = tableName.toStdString();

    for (const auto &row : columns.rows) {
        sc::ColumnDefinition column;
        column.name = row.value(0).toString().toStdString();
        const auto native = row.value(1).toString().toStdString();
        if (const auto type = pg ? sc::catalogTypeFromText(sc::Dialect::PostgreSQL, native)
                                 : quesail::federatedMySqlInteger(native)) {
            column.type = pg ? sc::typeCategory({native}, sc::Dialect::PostgreSQL)
                             : sc::ValueType::Integer;
            column.sqlType = std::make_shared<const sc::SqlType>(*type);
        }
        definition.columns.push_back(std::move(column));
    }
    return definition;
}

QVariant localValueToVariant(const opt::LocalValue &value, qint64 &bytesOut) {
    return std::visit([&bytesOut](const auto &v) -> QVariant {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
            return QVariant();
        } else if constexpr (std::is_same_v<T, std::int64_t>) {
            bytesOut += sizeof(qlonglong);
            return QVariant::fromValue<qlonglong>(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            bytesOut += sizeof(bool);
            return QVariant(v);
        } else if constexpr (std::is_same_v<T, opt::LocalText>) {
            const auto sv = v.utf8();
            bytesOut += static_cast<qint64>(sv.size());
            return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
        } else if constexpr (std::is_same_v<T, opt::LocalNumeric>) {
            const std::string dec = v.decimal();
            bytesOut += static_cast<qint64>(dec.size());
            return QString::fromStdString(dec);
        } else {
            return QVariant();
        }
    }, value);
}

quesail::QueryResult interpretationToQueryResult(const opt::Interpretation &interp, qint64 elapsedMs) {
    quesail::QueryResult result;
    result.elapsedMs = elapsedMs;
    result.columns.reserve(static_cast<int>(interp.columns.size()));
    for (const auto &col : interp.columns)
        result.columns << QString::fromStdString(col);

    result.rows.reserve(static_cast<int>(interp.rows.size()));
    qint64 bytes = 0;
    for (const auto &inRow : interp.rows) {
        QVector<QVariant> outRow;
        outRow.reserve(static_cast<int>(inRow.size()));
        for (const auto &cell : inRow)
            outRow.push_back(localValueToVariant(cell, bytes));
        result.rows.push_back(std::move(outRow));
    }
    result.cachedBytes = bytes;
    return result;
}

} // namespace

FederatedQueryPane::FederatedQueryPane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), authenticate_(std::move(authenticate)) {
    setObjectName("federatedQueryPane");
    kind = quesail::WorkspaceTabKind::Definition;

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top card: Source bindings
    topCard_ = new QFrame(this);
    quesail::ui::styleToolbarStrip(topCard_);
    auto *topLayout = new QVBoxLayout(topCard_);
    topLayout->setContentsMargins(10, 8, 10, 8);
    topLayout->setSpacing(6);

    auto *topHeader = new QHBoxLayout();
    topHeader->setContentsMargins(0, 0, 0, 0);
    topHeader->setSpacing(8);

    auto *cardTitle = new QLabel(QStringLiteral("联邦源表绑定"), topCard_);
    cardTitle->setObjectName("sectionTitle");
    topHeader->addWidget(cardTitle);

    auto *hintBadge = quesail::ui::makeBadgeLabel(
        QStringLiteral("PostgreSQL 语法 · SQL 中使用 逻辑源名.Schema.表名"), QStringLiteral("default"), topCard_);
    topHeader->addWidget(hintBadge);
    topHeader->addStretch(1);

    addBindingButton_ = new quesail::ui::Button(QStringLiteral("添加源表"), QStringLiteral("addFederatedSource"),
                                                quesail::ui::QuickActionIcon::Add, topCard_);
    removeBindingButton_ = new quesail::ui::Button(QStringLiteral("移除源表"), QStringLiteral("removeFederatedSource"),
                                                   quesail::ui::QuickActionIcon::Remove, topCard_);
    topHeader->addWidget(addBindingButton_);
    topHeader->addWidget(removeBindingButton_);
    topLayout->addLayout(topHeader);

    bindingsTable_ = new QTableWidget(0, 4, topCard_);
    bindingsTable_->setObjectName("federatedBindingsTable");
    bindingsTable_->setHorizontalHeaderLabels({QStringLiteral("逻辑源名"), QStringLiteral("连接"),
                                             QStringLiteral("Schema"), QStringLiteral("表名")});
    bindingsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    bindingsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    bindingsTable_->verticalHeader()->setVisible(false);
    bindingsTable_->verticalHeader()->setDefaultSectionSize(34);
    bindingsTable_->setMinimumHeight(104);
    bindingsTable_->setMaximumHeight(180);
    auto *hHeader = bindingsTable_->horizontalHeader();
    hHeader->setSectionResizeMode(0, QHeaderView::Interactive);
    hHeader->setSectionResizeMode(1, QHeaderView::Stretch);
    hHeader->setSectionResizeMode(2, QHeaderView::Interactive);
    hHeader->setSectionResizeMode(3, QHeaderView::Stretch);
    bindingsTable_->setColumnWidth(0, 120);
    bindingsTable_->setColumnWidth(2, 130);
    topLayout->addWidget(bindingsTable_);

    root->addWidget(topCard_);

    // Middle & Bottom splitter
    mainSplitter_ = new QSplitter(Qt::Vertical, this);
    mainSplitter_->setChildrenCollapsible(false);

    // SQL Editor section
    auto *editorContainer = new QFrame(mainSplitter_);
    quesail::ui::styleFlatPanel(editorContainer);
    auto *editorLayout = new QVBoxLayout(editorContainer);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(0);

    auto *queryBar = new QWidget(editorContainer);
    queryBar->setObjectName("queryToolbar");
    queryBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *barLayout = new QHBoxLayout(queryBar);
    quesail::ui::compactToolbarRow(barLayout, 4, 4, 8);
    barLayout->setSpacing(6);

    runButton_ = new quesail::ui::Button(QStringLiteral("运行联邦查询"), QStringLiteral("runQuery"),
                                         quesail::ui::QuickActionIcon::Run, queryBar);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("stopQuery"),
                                          quesail::ui::QuickActionIcon::Stop, queryBar);
    barLayout->addWidget(runButton_);
    barLayout->addWidget(stopButton_);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("就绪：绑定至少一个 SQLite / PostgreSQL / MySQL 源表后运行查询"), queryBar);
    statusLabel_->setObjectName("muted");
    barLayout->addWidget(statusLabel_, 1);

    editorLayout->addWidget(queryBar);

    sqlEditor_ = new QPlainTextEdit(editorContainer);
    sqlEditor_->setObjectName("federatedSqlEditor");
    sqlEditor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlEditor_->setPlaceholderText(QStringLiteral(
        "SELECT a.id, a.name, SUM(b.amount) AS total\n"
        "FROM src_a.main.users a\n"
        "JOIN src_b.public.orders b ON a.id = b.user_id\n"
        "GROUP BY a.id, a.name\n"
        "ORDER BY total DESC\n"
        "LIMIT 100"));
    sqlEditor_->setMinimumHeight(110);
    editorLayout->addWidget(sqlEditor_, 1);

    mainSplitter_->addWidget(editorContainer);

    // Bottom QTabWidget: Result Table + Chart View
    outputTabs_ = new QTabWidget(mainSplitter_);
    outputTabs_->setObjectName("federatedOutputTabs");

    resultModel_ = new ResultModel(this);
    resultTable_ = new QTableView(outputTabs_);
    resultTable_->setObjectName("federatedResultTable");
    resultTable_->setModel(resultModel_);
    resultTable_->setAlternatingRowColors(true);
    resultTable_->setSelectionBehavior(QAbstractItemView::SelectItems);
    resultTable_->verticalHeader()->setDefaultSectionSize(24);
    resultTable_->horizontalHeader()->setSectionsClickable(true);
    resultTable_->horizontalHeader()->setSortIndicatorShown(true);
    connect(resultTable_->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int col) {
        const auto current = resultModel_->sortColumns();
        Qt::SortOrder nextOrder = Qt::AscendingOrder;
        if (!current.isEmpty() && current.first().column == col) {
            nextOrder = current.first().order == Qt::AscendingOrder
                            ? Qt::DescendingOrder
                            : Qt::AscendingOrder;
        }
        resultModel_->setSortColumn(col, nextOrder);
        resultTable_->horizontalHeader()->setSortIndicator(col, nextOrder);
    });

    chartView_ = new ChartViewWidget(outputTabs_);

    outputTabs_->addTab(resultTable_, QStringLiteral("结果表格"));
    outputTabs_->addTab(chartView_, QStringLiteral("可视化图表"));

    mainSplitter_->addWidget(outputTabs_);
    mainSplitter_->setStretchFactor(0, 2);
    mainSplitter_->setStretchFactor(1, 3);

    root->addWidget(mainSplitter_, 1);

    // Connections
    connect(addBindingButton_, &QToolButton::clicked, this, [this] { addBindingRow(); });
    connect(removeBindingButton_, &QToolButton::clicked, this, [this] { removeSelectedBindingRow(); });
    connect(bindingsTable_, &QTableWidget::itemSelectionChanged, this, [this] { updateActionStates(); });
    connect(runButton_, &QToolButton::clicked, this, [this] { runFederatedQuery(); });
    connect(stopButton_, &QToolButton::clicked, this, [this] { stopFederatedQuery(); });

    // Seed two default binding rows for convenient cross-database queries
    addBindingRow(QStringLiteral("src_a"));
    addBindingRow(QStringLiteral("src_b"));
    updateActionStates();
}

FederatedQueryPane::~FederatedQueryPane() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (activeThread_) {
        activeThread_->disconnect(this);
        activeThread_->quit();
        activeThread_->wait();
    }
}

void FederatedQueryPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void FederatedQueryPane::refreshConnections() {
    for (int row = 0; row < bindingsTable_->rowCount(); ++row) {
        if (auto *combo = dynamic_cast<quesail::ui::Select *>(bindingsTable_->cellWidget(row, 1))) {
            const QString currentId = combo->currentData().toString();
            populateConnectionCombo(combo, currentId);
        }
    }
    updateActionStates();
}

QString FederatedQueryPane::nextSourceAlias() const {
    QSet<QString> used;
    for (int row = 0; row < bindingsTable_->rowCount(); ++row) {
        if (auto *edit = dynamic_cast<quesail::ui::TextInput *>(bindingsTable_->cellWidget(row, 0)))
            used.insert(edit->text().trimmed());
    }
    for (int i = 0; i < 26; ++i) {
        const QString candidate = QStringLiteral("src_%1").arg(QLatin1Char('a' + i));
        if (!used.contains(candidate))
            return candidate;
    }
    for (int i = 1; i <= 128; ++i) {
        const QString candidate = QStringLiteral("src_%1").arg(i);
        if (!used.contains(candidate))
            return candidate;
    }
    return QStringLiteral("src_x");
}

void FederatedQueryPane::populateConnectionCombo(quesail::ui::Select *combo, const QString &selectedProfileId) {
    QSignalBlocker blocker(combo);
    combo->clear();
    if (!profiles_)
        return;

    int selectedIdx = -1;
    for (const auto &profile : *profiles_) {
        const QString label = isSupportedFederatedDriver(profile.driver)
                                  ? profile.name
                                  : quesail::trText(QStringLiteral("%1（不支持联邦）")).arg(profile.name);
        combo->addItem(quesail::ui::connectionListIcon(profile.driver), label, profile.id);
        if (!selectedProfileId.isEmpty() && profile.id == selectedProfileId)
            selectedIdx = combo->count() - 1;
    }
    if (selectedIdx >= 0)
        combo->setCurrentIndex(selectedIdx);
    else if (combo->count() > 0)
        combo->setCurrentIndex(0);
}

void FederatedQueryPane::addBindingRow(const QString &defaultAlias) {
    if (bindingsTable_->rowCount() >= kMaxFederatedBindings) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("添加源表"),
                                            QStringLiteral("最多支持绑定 64 个联邦源表。"));
        return;
    }

    const int row = bindingsTable_->rowCount();
    bindingsTable_->insertRow(row);

    auto *aliasEdit = new quesail::ui::TextInput(bindingsTable_);
    aliasEdit->setText(defaultAlias.isEmpty() ? nextSourceAlias() : defaultAlias);
    aliasEdit->setPlaceholderText(QStringLiteral("如 src_a"));

    auto *connCombo = new quesail::ui::Select(bindingsTable_);
    connCombo->setProperty("elideCurrentText", true);
    QString preselectId;
    if (profiles_ && !profiles_->isEmpty())
        preselectId = profiles_->at(std::min<int>(row, profiles_->size() - 1)).id;
    populateConnectionCombo(connCombo, preselectId);

    auto *schemaEdit = new quesail::ui::TextInput(bindingsTable_);
    schemaEdit->setPlaceholderText(QStringLiteral("main / public / 库名"));

    auto *tableEdit = new quesail::ui::TextInput(bindingsTable_);
    tableEdit->setPlaceholderText(QStringLiteral("表名"));

    bindingsTable_->setCellWidget(row, 0, aliasEdit);
    bindingsTable_->setCellWidget(row, 1, connCombo);
    bindingsTable_->setCellWidget(row, 2, schemaEdit);
    bindingsTable_->setCellWidget(row, 3, tableEdit);

    QPointer<quesail::ui::Select> comboPtr(connCombo);
    connect(connCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, comboPtr] {
        if (!comboPtr)
            return;
        for (int r = 0; r < bindingsTable_->rowCount(); ++r) {
            if (bindingsTable_->cellWidget(r, 1) == comboPtr.data()) {
                onRowConnectionChanged(r);
                break;
            }
        }
    });

    onRowConnectionChanged(row);
    updateActionStates();
}

void FederatedQueryPane::removeSelectedBindingRow() {
    if (busy_ || externalBusy_)
        return;
    int row = bindingsTable_->currentRow();
    if (row < 0 && bindingsTable_->rowCount() > 0)
        row = bindingsTable_->rowCount() - 1;
    if (row < 0 || row >= bindingsTable_->rowCount())
        return;
    bindingsTable_->removeRow(row);
    updateActionStates();
}

void FederatedQueryPane::onRowConnectionChanged(int row) {
    if (row < 0 || row >= bindingsTable_->rowCount())
        return;
    auto *combo = dynamic_cast<quesail::ui::Select *>(bindingsTable_->cellWidget(row, 1));
    auto *schemaEdit = dynamic_cast<quesail::ui::TextInput *>(bindingsTable_->cellWidget(row, 2));
    if (!combo || !schemaEdit)
        return;

    const auto profile = findProfile(combo->currentData().toString());
    if (!profile)
        return;

    const QString suggested = defaultSchemaForProfile(*profile);
    const QString lastAuto = schemaEdit->property("lastAutoSchema").toString();
    if (schemaEdit->text().trimmed().isEmpty() || schemaEdit->text() == lastAuto)
        schemaEdit->setText(suggested);
    schemaEdit->setProperty("lastAutoSchema", suggested);
}

QString FederatedQueryPane::defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const {
    if (profile.driver == quesail::DatabaseKind::SQLite)
        return QStringLiteral("main");
    if (profile.driver == quesail::DatabaseKind::PostgreSQL)
        return QStringLiteral("public");
    if (quesail::isMySqlFamily(profile.driver))
        return profile.database;
    return {};
}

std::optional<quesail::ConnectionProfile> FederatedQueryPane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> FederatedQueryPane::authenticateProfile(const QString &profileId) {
    if (authenticate_)
        return authenticate_(profileId);
    return findProfile(profileId);
}

void FederatedQueryPane::updateActionStates() {
    const bool locked = busy_ || externalBusy_;
    addBindingButton_->setEnabled(!locked && bindingsTable_->rowCount() < kMaxFederatedBindings);
    removeBindingButton_->setEnabled(!locked && bindingsTable_->rowCount() > 0);
    bindingsTable_->setEnabled(!locked);
    sqlEditor_->setReadOnly(locked);
    runButton_->setEnabled(!locked);
    stopButton_->setEnabled(busy_);
}

void FederatedQueryPane::stopFederatedQuery() {
    if (activeCancel_) {
        activeCancel_->store(true);
        statusLabel_->setText(QStringLiteral("正在停止联邦查询"));
    }
}

void FederatedQueryPane::runFederatedQuery() {
    if (busy_ || externalBusy_)
        return;

    const QString sql = sqlEditor_->toPlainText().trimmed();
    if (sql.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("运行联邦查询"),
                                            QStringLiteral("请先输入需要执行的联邦 SQL 查询语句。"));
        return;
    }

    QVector<BindingDraft> drafts;
    const QRegularExpression aliasPattern(QStringLiteral("\\A[a-z_][a-z0-9_]{0,62}\\z"));
    std::map<QString, QString> aliasToProfileId;
    std::set<std::tuple<QString, QString, QString>> uniqueTables;

    for (int row = 0; row < bindingsTable_->rowCount(); ++row) {
        auto *aliasEdit = dynamic_cast<quesail::ui::TextInput *>(bindingsTable_->cellWidget(row, 0));
        auto *connCombo = dynamic_cast<quesail::ui::Select *>(bindingsTable_->cellWidget(row, 1));
        auto *schemaEdit = dynamic_cast<quesail::ui::TextInput *>(bindingsTable_->cellWidget(row, 2));
        auto *tableEdit = dynamic_cast<quesail::ui::TextInput *>(bindingsTable_->cellWidget(row, 3));
        if (!aliasEdit || !connCombo || !schemaEdit || !tableEdit)
            continue;

        const QString alias = aliasEdit->text().trimmed();
        const QString profileId = connCombo->currentData().toString();
        const QString schema = schemaEdit->text().trimmed();
        const QString table = tableEdit->text().trimmed();

        // Allow trailing completely blank rows if user didn't fill table name? Only if table & alias empty.
        if (alias.isEmpty() && table.isEmpty())
            continue;

        if (!aliasPattern.match(alias).hasMatch()) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("源表配置有误"),
                quesail::trText(QStringLiteral("第 %1 行逻辑源名无效：需以小写字母或下划线开头，仅含小写字母、数字和下划线。")).arg(row + 1));
            return;
        }
        if (profileId.isEmpty() || schema.isEmpty() || table.isEmpty()) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("源表配置不完整"),
                quesail::trText(QStringLiteral("第 %1 行请完整填写逻辑源名、连接、Schema 与表名。")).arg(row + 1));
            return;
        }
        const auto [aliasIt, insertedAlias] = aliasToProfileId.emplace(alias, profileId);
        if (!insertedAlias && aliasIt->second != profileId) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("逻辑源名冲突"),
                quesail::trText(QStringLiteral("逻辑源名 \"%1\" 绑定了不同的连接，请为不同连接使用不同的逻辑源名。")).arg(alias));
            return;
        }
        if (!uniqueTables.emplace(alias, schema, table).second) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("重复绑定"),
                quesail::trText(QStringLiteral("源表 %1.%2.%3 重复绑定。")).arg(alias, schema, table));
            return;
        }
        drafts.push_back({alias, profileId, schema, table});
    }

    if (drafts.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("运行联邦查询"),
                                            QStringLiteral("请至少配置一个有效的源表绑定。"));
        return;
    }
    if (aliasToProfileId.size() > kMaxFederatedSources || drafts.size() > kMaxFederatedBindings) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("超出联邦限制"),
                                            QStringLiteral("最多支持 16 个逻辑源和 64 张绑定表。"));
        return;
    }

    // Authenticate every distinct referenced connection on the GUI thread BEFORE starting worker.
    std::map<QString, quesail::ConnectionProfile> authenticatedByProfileId;
    for (const auto &entry : aliasToProfileId) {
        const QString &profileId = entry.second;
        if (authenticatedByProfileId.count(profileId))
            continue;
        const auto profileOpt = authenticateProfile(profileId);
        if (!profileOpt) {
            statusLabel_->setText(QStringLiteral("已取消连接认证"));
            return;
        }
        if (!isSupportedFederatedDriver(profileOpt->driver)) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("不支持的数据源类型"),
                quesail::trText(QStringLiteral("连接 \"%1\" 的驱动类型暂不支持联邦查询（目前支持 SQLite、PostgreSQL、MySQL、MariaDB）。"))
                    .arg(profileOpt->name));
            return;
        }
        authenticatedByProfileId.emplace(profileId, *profileOpt);
    }

    struct WorkerTableSpec {
        QString sourceAlias;
        QString schema;
        QString table;
        quesail::ConnectionProfile profile;
    };
    QVector<WorkerTableSpec> workerSpecs;
    workerSpecs.reserve(drafts.size());
    for (const auto &d : drafts) {
        auto prof = authenticatedByProfileId.at(d.profileId);
        if (prof.driver == quesail::DatabaseKind::SQLite && d.schema != QLatin1String("main")) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("SQLite Schema 无效"),
                quesail::trText(QStringLiteral("SQLite 源表 %1.%2.%3 必须使用 main 作为 Schema。"))
                    .arg(d.sourceAlias, d.schema, d.table));
            return;
        }
        workerSpecs.push_back({d.sourceAlias, d.schema, d.table, std::move(prof)});
    }

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    statusLabel_->setText(QStringLiteral("正在连接源库并执行联邦查询"));
    updateActionStates();

    struct FederatedOutcome {
        quesail::QueryResult result;
        QString error;
        bool cancelled = false;
    };
    auto outcome = std::make_shared<FederatedOutcome>();
    const auto trackedTask = quesail::ui::trackBackgroundTask(
        this, {QStringLiteral("联邦查询"), quesail::trText(QStringLiteral("%1 个数据源")).arg(workerSpecs.size()), {}, {}}, cancel);

    auto *thread = QThread::create([sql, workerSpecs, cancel, outcome] {
        QElapsedTimer timer;
        timer.start();
        try {
            sc::LanguageOptions options;
            std::string queryText = sql.toStdString();
            if (queryText.size() > options.limits.sourceBytes)
                throw std::runtime_error("SQL 语句超出最大字节限制");

            const auto syntax = sc::compile(sc::Dialect::PostgreSQL, queryText, options);
            if (!syntax->syntaxValid)
                throw std::runtime_error(formatDiagnostics(&syntax->source, syntax->diagnostics).toStdString());
            if (syntax->model.roots.size() != 1 || syntax->model.front().kind != sc::StatementKind::Select)
                throw std::runtime_error("联邦查询仅支持单条 SELECT 或 VALUES 查询语句");

            struct OpenedSource {
                quesail::ConnectionProfile profile;
                std::unique_ptr<quesail::Database> connection;
            };
            std::map<QString, OpenedSource> sources;
            sc::MemoryCatalog catalog;
            std::vector<quesail::FederatedTableBinding> bindings;
            bindings.reserve(static_cast<std::size_t>(workerSpecs.size()));

            for (const auto &spec : workerSpecs) {
                if (cancel->load()) {
                    outcome->cancelled = true;
                    return;
                }
                auto it = sources.find(spec.sourceAlias);
                if (it == sources.end()) {
                    OpenedSource opened;
                    opened.profile = spec.profile;
                    opened.connection = quesail::connectDatabase(opened.profile);
                    const auto runTx = [&](const char *txSql) {
                        const auto res = opened.connection->execute(QString::fromLatin1(txSql), {}, cancel);
                        if (!res.error.isEmpty())
                            throw std::runtime_error(res.error.toStdString());
                    };
                    if (opened.profile.driver == quesail::DatabaseKind::PostgreSQL) {
                        runTx("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
                    } else if (opened.profile.driver == quesail::DatabaseKind::MySQL ||
                               opened.profile.driver == quesail::DatabaseKind::MariaDB) {
                        runTx("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ");
                        runTx("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY");
                    } else {
                        runTx("BEGIN");
                    }
                    it = sources.emplace(spec.sourceAlias, std::move(opened)).first;
                }

                auto &conn = *it->second.connection;
                const auto driver = it->second.profile.driver;
                catalog.tables.push_back(
                    driver == quesail::DatabaseKind::SQLite
                        ? inspectSqliteTable(conn, spec.sourceAlias, spec.schema, spec.table, cancel)
                        : inspectServerTable(conn, driver, spec.sourceAlias, spec.schema, spec.table, cancel));

                bindings.push_back({spec.sourceAlias.toStdString(),
                                    spec.schema.toStdString(),
                                    spec.table.toStdString(),
                                    driver,
                                    &conn,
                                    spec.schema,
                                    spec.table});
            }

            if (cancel->load()) {
                outcome->cancelled = true;
                return;
            }

            const auto compiled = sc::compile(sc::Dialect::PostgreSQL, std::move(queryText),
                                              options, &catalog, {"", "", sc::Dialect::PostgreSQL});
            if (!compiled->ok())
                throw std::runtime_error(formatDiagnostics(&compiled->source, compiled->diagnostics).toStdString());

            const auto interp = quesail::executeFederatedQuery(compiled->model, bindings, cancel);
            if (cancel->load()) {
                outcome->cancelled = true;
                return;
            }
            if (!interp.ok())
                throw std::runtime_error(formatDiagnostics(&compiled->source, interp.diagnostics).toStdString());

            outcome->result = interpretationToQueryResult(interp, timer.elapsed());
        } catch (const std::exception &e) {
            if (cancel->load())
                outcome->cancelled = true;
            else
                outcome->error = QString::fromUtf8(e.what());
        } catch (...) {
            if (cancel->load())
                outcome->cancelled = true;
            else
                outcome->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });

    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, outcome, trackedTask] {
        busy_ = false;
        activeCancel_.reset();
        activeThread_.clear();
        updateActionStates();

        if (outcome->cancelled) {
            trackedTask->finish({QStringLiteral("联邦查询已停止"), {}, {}, {}, true, {}});
            quesail::ui::setStatusLabelText(statusLabel_, QStringLiteral("联邦查询已停止"), quesail::ui::StatusTone::Warning);
            return;
        }
        if (!outcome->error.isEmpty()) {
            trackedTask->finish({{}, outcome->error, {}, {}, false, {}});
            quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("查询失败：%1")).arg(outcome->error.section(QLatin1Char('\n'), 0, 0)), quesail::ui::StatusTone::Error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("联邦查询失败"), outcome->error);
            return;
        }

        resultModel_->setResult(outcome->result);
        chartView_->setResult(outcome->result);
        if (resultModel_->rowCount() <= 200) resultTable_->resizeColumnsToContents(); // perf-allow: capped at <=200 rows
        for (int c = 0; c < resultModel_->columnCount(); ++c) {
            if (resultTable_->columnWidth(c) > 280)
                resultTable_->setColumnWidth(c, 280);
        }

        const QString summary = quesail::trText(QStringLiteral("执行完成：%1 行，%2 列，耗时 %3 ms"))
            .arg(outcome->result.rows.size())
            .arg(outcome->result.columns.size())
            .arg(outcome->result.elapsedMs);
        trackedTask->finish({summary, {}, {}, {}, false, {}});
        statusLabel_->setText(summary);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}
