// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "olap_table_design_pane.hpp"

#include "components.hpp"
#include "database_job.hpp"
#include "editor.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QVBoxLayout>
#include <functional>
#include <utility>

using namespace quesail;
using namespace quesail::ui;

namespace {

constexpr int kColName = 0;
constexpr int kColType = 1;
constexpr int kColNullable = 2;
constexpr int kColIsKey = 3;
constexpr int kColDefault = 4;
constexpr int kColExtra = 5;
constexpr int kColComment = 6;
constexpr int kColumnFieldCount = 7;

QStringList splitCommaList(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty())
            out << trimmed;
    }
    return out;
}

QHash<QString, QString> parseClickHouseSettings(const QString &raw) {
    QHash<QString, QString> out;
    const QStringList entries = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &entry : entries) {
        const int eq = entry.indexOf(QLatin1Char('='));
        if (eq < 0) {
            const QString trimmed = entry.trimmed();
            if (!trimmed.isEmpty())
                out.insert(trimmed, QString{});
            continue;
        }
        const QString key = entry.left(eq).trimmed();
        const QString val = entry.mid(eq + 1).trimmed();
        if (!key.isEmpty() || !val.isEmpty())
            out.insert(key, val);
    }
    return out;
}

void styleOlapBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto c = quesail::activeThemeSpec().colors;
    QString bg = c.bgSubtle;
    QString fg = c.textSecondary;
    QString border = c.border;
    if (kind == QLatin1String("danger") || kind == QLatin1String("prod")) {
        bg = c.badgeProdBg;
        fg = c.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("warning") || kind == QLatin1String("test")) {
        bg = c.badgeTestBg;
        fg = c.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("success") || kind == QLatin1String("dev")) {
        bg = c.badgeDevBg;
        fg = c.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:2px 10px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

void styleOlapCard(QFrame *card) {
    if (!card)
        return;
    const auto c = quesail::activeThemeSpec().colors;
    card->setStyleSheet(QStringLiteral("QFrame#%1 { background:%2; border:1px solid %3; border-radius:6px; }")
                            .arg(card->objectName(), c.bgSurface, c.borderSubtle));
}

} // namespace

class OlapTableDesignPane::ColumnTableModel final : public QAbstractTableModel {
public:
    explicit ColumnTableModel(bool clickHouseMode, QObject *parent = nullptr)
        : QAbstractTableModel(parent), clickHouseMode_(clickHouseMode) {}

    const QVector<OlapColumnSpec> &columns() const { return columns_; }

    void setColumns(QVector<OlapColumnSpec> columns) {
        beginResetModel();
        columns_ = std::move(columns);
        endResetModel();
    }

    int appendColumn(const OlapColumnSpec &spec) {
        const int row = columns_.size();
        beginInsertRows(QModelIndex(), row, row);
        columns_.append(spec);
        endInsertRows();
        return row;
    }

    void removeRowAt(int row) {
        if (row < 0 || row >= columns_.size())
            return;
        beginRemoveRows(QModelIndex(), row, row);
        columns_.removeAt(row);
        endRemoveRows();
    }

    bool moveRowBy(int row, int delta) {
        const int target = row + delta;
        if (row < 0 || row >= columns_.size() || target < 0 || target >= columns_.size() || row == target)
            return false;
        beginMoveRows(QModelIndex(), row, row, QModelIndex(), delta > 0 ? target + 1 : target);
        columns_.swapItemsAt(row, target);
        endMoveRows();
        return true;
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : columns_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : kColumnFieldCount;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation == Qt::Vertical && role == Qt::DisplayRole)
            return section + 1;
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case kColName: return quesail::trText(QStringLiteral("列名"));
        case kColType: return quesail::trText(QStringLiteral("数据类型"));
        case kColNullable: return quesail::trText(QStringLiteral("可空"));
        case kColIsKey: return quesail::trText(QStringLiteral("键列"));
        case kColDefault: return quesail::trText(QStringLiteral("默认值"));
        case kColExtra:
            return clickHouseMode_ ? quesail::trText(QStringLiteral("压缩编码 (CODEC)"))
                                   : quesail::trText(QStringLiteral("聚合类型"));
        case kColComment: return quesail::trText(QStringLiteral("注释"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == kColNullable || index.column() == kColIsKey)
            return base | Qt::ItemIsUserCheckable;
        return base | Qt::ItemIsEditable;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= columns_.size())
            return {};
        const auto &col = columns_.at(index.row());
        if (index.column() == kColNullable)
            return role == Qt::CheckStateRole ? QVariant(col.nullable ? Qt::Checked : Qt::Unchecked) : QVariant{};
        if (index.column() == kColIsKey)
            return role == Qt::CheckStateRole ? QVariant(col.isKey ? Qt::Checked : Qt::Unchecked) : QVariant{};
        if (role != Qt::DisplayRole && role != Qt::EditRole)
            return {};
        switch (index.column()) {
        case kColName: return col.name;
        case kColType: return col.type;
        case kColDefault: return col.defaultExpr;
        case kColExtra: return clickHouseMode_ ? col.codec : col.aggregateKind;
        case kColComment: return col.comment;
        default: return {};
        }
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!index.isValid() || index.row() < 0 || index.row() >= columns_.size())
            return false;
        auto &col = columns_[index.row()];
        if (index.column() == kColNullable && role == Qt::CheckStateRole) {
            const bool checked = (value.toInt() == Qt::Checked);
            if (col.nullable == checked)
                return false;
            col.nullable = checked;
            emit dataChanged(index, index, {Qt::CheckStateRole});
            return true;
        }
        if (index.column() == kColIsKey && role == Qt::CheckStateRole) {
            const bool checked = (value.toInt() == Qt::Checked);
            if (col.isKey == checked)
                return false;
            col.isKey = checked;
            emit dataChanged(index, index, {Qt::CheckStateRole});
            if (onKeyFlagsChanged)
                onKeyFlagsChanged();
            return true;
        }
        if (role != Qt::EditRole)
            return false;
        const QString text = value.toString();
        bool changed = false;
        bool keyNameAffected = false;
        switch (index.column()) {
        case kColName:
            changed = (col.name != text);
            col.name = text;
            keyNameAffected = changed && col.isKey;
            break;
        case kColType:
            changed = (col.type != text);
            col.type = text;
            break;
        case kColDefault:
            changed = (col.defaultExpr != text);
            col.defaultExpr = text;
            break;
        case kColExtra:
            if (clickHouseMode_) {
                changed = (col.codec != text);
                col.codec = text;
            } else {
                changed = (col.aggregateKind != text);
                col.aggregateKind = text;
            }
            break;
        case kColComment:
            changed = (col.comment != text);
            col.comment = text;
            break;
        default:
            return false;
        }
        if (!changed)
            return false;
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        if (keyNameAffected && onKeyFlagsChanged)
            onKeyFlagsChanged();
        return true;
    }

    std::function<void()> onKeyFlagsChanged;

private:
    QVector<OlapColumnSpec> columns_;
    bool clickHouseMode_ = true;
};

OlapTableDesignPane::OlapTableDesignPane(const ConnectionProfile &profile,
                                         const CatalogNode &node,
                                         QWidget *parent)
    : WorkspacePane(parent), profile_(profile), node_(node) {
    kind = WorkspaceTabKind::CreateTable;
    profileId = profile.id;
    database = node.database.isEmpty() ? profile.database : node.database;
    setObjectName(QStringLiteral("olapTableDesignPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Top toolbar row: database icon, engine/connection context, validation badge, actions
    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);
    auto *iconLabel = new QLabel(this);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(16, 16));
    toolbar->addWidget(iconLabel);

    const QString scopeText = database.isEmpty()
                                  ? QStringLiteral("%1 · %2").arg(engineLabel(), profile_.name)
                                  : QStringLiteral("%1 · %2 / %3").arg(engineLabel(), profile_.name, database);
    contextLabel_ = new QLabel(scopeText, this);
    contextLabel_->setObjectName(QStringLiteral("olapContextLabel"));
    contextLabel_->setTextFormat(Qt::PlainText);
    contextLabel_->setProperty("i18nSkip", true);
    toolbar->addWidget(contextLabel_);

    validationBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("校验中")), QStringLiteral("warning"), this);
    validationBadge_->setObjectName(QStringLiteral("olapValidationBadge"));
    toolbar->addWidget(validationBadge_);
    toolbar->addStretch(1);

    executeBtn_ = new Button(quesail::trText(QStringLiteral("执行")), QStringLiteral("olapExecuteButton"),
                             QuickActionIcon::Run, this);
    executeBtn_->setProperty("primary", true);
    openQueryBtn_ = new Button(quesail::trText(QStringLiteral("在查询中打开")),
                               QStringLiteral("olapOpenInQueryButton"), QuickActionIcon::NewQuery, this);
    copySqlBtn_ = new Button(quesail::trText(QStringLiteral("复制 DDL")), QStringLiteral("olapCopySqlButton"),
                             QuickActionIcon::Copy, this);
    toolbar->addWidget(executeBtn_);
    toolbar->addWidget(openQueryBtn_);
    toolbar->addWidget(copySqlBtn_);
    root->addLayout(toolbar);

    statusBanner_ = new QLabel(this);
    statusBanner_->setObjectName(QStringLiteral("olapExecutionStatus"));
    statusBanner_->setTextFormat(Qt::PlainText);
    statusBanner_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusBanner_->setWordWrap(true);
    statusBanner_->setProperty("i18nSkip", true);
    root->addWidget(statusBanner_);
    statusBanner_->hide();

    // Main horizontal splitter: left designer form + columns, right live DDL preview
    auto *mainSplitter = new QSplitter(Qt::Horizontal, this);
    mainSplitter->setObjectName(QStringLiteral("olapMainSplitter"));
    mainSplitter->setChildrenCollapsible(false);

    auto *leftScroll = new QScrollArea(mainSplitter);
    leftScroll->setWidgetResizable(true);
    leftScroll->setFrameShape(QFrame::NoFrame);
    auto *leftContainer = new QWidget(leftScroll);
    auto *leftLayout = new QVBoxLayout(leftContainer);
    leftLayout->setContentsMargins(0, 0, 6, 0);
    leftLayout->setSpacing(10);

    // Common table metadata card
    basicCard_ = new QFrame(leftContainer);
    basicCard_->setObjectName(QStringLiteral("olapBasicCard"));
    auto *basicForm = new QFormLayout(basicCard_);
    basicForm->setContentsMargins(12, 10, 12, 10);
    basicForm->setHorizontalSpacing(14);
    basicForm->setVerticalSpacing(7);
    basicForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    databaseEdit_ = new TextInput(basicCard_);
    databaseEdit_->setObjectName(QStringLiteral("olapDatabaseEdit"));
    databaseEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 analytics")));
    databaseEdit_->setText(database);

    tableNameEdit_ = new TextInput(basicCard_);
    tableNameEdit_->setObjectName(QStringLiteral("olapTableNameEdit"));
    tableNameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("必填，例如 user_events")));

    tableCommentEdit_ = new TextInput(basicCard_);
    tableCommentEdit_->setObjectName(QStringLiteral("olapTableCommentEdit"));
    tableCommentEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选表注释")));

    basicForm->addRow(quesail::trText(QStringLiteral("数据库")), databaseEdit_);
    basicForm->addRow(quesail::trText(QStringLiteral("表名称")), tableNameEdit_);
    basicForm->addRow(quesail::trText(QStringLiteral("表注释")), tableCommentEdit_);
    leftLayout->addWidget(basicCard_);

    // Column editor card
    columnsCard_ = new QFrame(leftContainer);
    columnsCard_->setObjectName(QStringLiteral("olapColumnsCard"));
    auto *columnsLayout = new QVBoxLayout(columnsCard_);
    columnsLayout->setContentsMargins(12, 10, 12, 10);
    columnsLayout->setSpacing(7);

    auto *colToolbar = new QHBoxLayout;
    colToolbar->setSpacing(6);
    colTitle_ = new QLabel(quesail::trText(QStringLiteral("字段定义")), columnsCard_);
    addColumnBtn_ = new Button(quesail::trText(QStringLiteral("添加字段")), QStringLiteral("olapAddColumn"),
                               QuickActionIcon::Add, columnsCard_);
    removeColumnBtn_ = new Button(quesail::trText(QStringLiteral("删除字段")), QStringLiteral("olapRemoveColumn"),
                                  QuickActionIcon::Remove, columnsCard_);
    moveUpBtn_ = new Button(quesail::trText(QStringLiteral("上移")), QStringLiteral("olapMoveColumnUp"),
                            QuickActionIcon::Up, columnsCard_);
    moveDownBtn_ = new Button(quesail::trText(QStringLiteral("下移")), QStringLiteral("olapMoveColumnDown"),
                              QuickActionIcon::Down, columnsCard_);
    colToolbar->addWidget(colTitle_);
    colToolbar->addStretch();
    colToolbar->addWidget(addColumnBtn_);
    colToolbar->addWidget(removeColumnBtn_);
    colToolbar->addWidget(moveUpBtn_);
    colToolbar->addWidget(moveDownBtn_);
    columnsLayout->addLayout(colToolbar);

    columnModel_ = new ColumnTableModel(isClickHouse(), this);
    columnsTable_ = new QTableView(columnsCard_);
    columnsTable_->setObjectName(QStringLiteral("olapColumnsTable"));
    columnsTable_->setModel(columnModel_);
    columnsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    columnsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    columnsTable_->setAlternatingRowColors(true);
    columnsTable_->verticalHeader()->setDefaultSectionSize(26);
    columnsTable_->horizontalHeader()->setStretchLastSection(true);
    columnsTable_->setColumnWidth(kColName, 110);
    columnsTable_->setColumnWidth(kColType, 120);
    columnsTable_->setColumnWidth(kColNullable, 44);
    columnsTable_->setColumnWidth(kColIsKey, 44);
    columnsTable_->setColumnWidth(kColDefault, 90);
    columnsTable_->setColumnWidth(kColExtra, 120);
    columnsTable_->setMinimumHeight(180);
    columnsLayout->addWidget(columnsTable_, 1);
    leftLayout->addWidget(columnsCard_, 1);

    // Engine-specific options card: build ONLY the controls for profile_.driver
    optionsCard_ = new QFrame(leftContainer);
    optionsCard_->setObjectName(QStringLiteral("olapOptionsCard"));
    auto *optionsForm = new QFormLayout(optionsCard_);
    optionsForm->setContentsMargins(12, 10, 12, 10);
    optionsForm->setHorizontalSpacing(14);
    optionsForm->setVerticalSpacing(7);
    optionsForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    if (isClickHouse()) {
        chEngineSelect_ = new Select(optionsCard_);
        chEngineSelect_->setObjectName(QStringLiteral("olapChEngineSelect"));
        populateClickHouseEngineSelect();

        chOrderByEdit_ = new TextInput(optionsCard_);
        chOrderByEdit_->setObjectName(QStringLiteral("olapChOrderByEdit"));
        chOrderByEdit_->setPlaceholderText(quesail::trText(QStringLiteral("必填，多个列以逗号分隔，例如 id, created_at")));

        chPrimaryKeyEdit_ = new TextInput(optionsCard_);
        chPrimaryKeyEdit_->setObjectName(QStringLiteral("olapChPrimaryKeyEdit"));
        chPrimaryKeyEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，默认与 ORDER BY 前缀一致")));

        chPartitionByEdit_ = new TextInput(optionsCard_);
        chPartitionByEdit_->setObjectName(QStringLiteral("olapChPartitionByEdit"));
        chPartitionByEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 toYYYYMM(created_at)")));

        chTtlEdit_ = new TextInput(optionsCard_);
        chTtlEdit_->setObjectName(QStringLiteral("olapChTtlEdit"));
        chTtlEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 created_at + INTERVAL 90 DAY DELETE")));

        chVersionColEdit_ = new TextInput(optionsCard_);
        chVersionColEdit_->setObjectName(QStringLiteral("olapChVersionColEdit"));
        chVersionColEdit_->setPlaceholderText(quesail::trText(QStringLiteral("ReplacingMergeTree 版本列或 Collapsing 符号列")));

        chZooPathEdit_ = new TextInput(optionsCard_);
        chZooPathEdit_->setObjectName(QStringLiteral("olapChZooPathEdit"));
        chZooPathEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如 /clickhouse/tables/{shard}/events")));

        chReplicaNameEdit_ = new TextInput(optionsCard_);
        chReplicaNameEdit_->setObjectName(QStringLiteral("olapChReplicaNameEdit"));
        chReplicaNameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如 {replica}")));

        chSettingsEdit_ = new TextInput(optionsCard_);
        chSettingsEdit_->setObjectName(QStringLiteral("olapChSettingsEdit"));
        chSettingsEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 index_granularity=8192")));

        optionsForm->addRow(quesail::trText(QStringLiteral("表引擎")), chEngineSelect_);
        optionsForm->addRow(QStringLiteral("Order By"), chOrderByEdit_);
        optionsForm->addRow(QStringLiteral("Primary Key"), chPrimaryKeyEdit_);
        optionsForm->addRow(QStringLiteral("Partition By"), chPartitionByEdit_);
        optionsForm->addRow(QStringLiteral("TTL"), chTtlEdit_);
        optionsForm->addRow(quesail::trText(QStringLiteral("版本/符号列")), chVersionColEdit_);
        optionsForm->addRow(quesail::trText(QStringLiteral("ZooKeeper 路径")), chZooPathEdit_);
        optionsForm->addRow(quesail::trText(QStringLiteral("副本名称")), chReplicaNameEdit_);
        optionsForm->addRow(QStringLiteral("SETTINGS"), chSettingsEdit_);
    } else {
        dorisModelSelect_ = new Select(optionsCard_);
        dorisModelSelect_->setObjectName(QStringLiteral("olapDorisModelSelect"));
        populateDorisModelSelect();

        dorisKeyColumnsEdit_ = new TextInput(optionsCard_);
        dorisKeyColumnsEdit_->setObjectName(QStringLiteral("olapDorisKeyColumnsEdit"));
        dorisKeyColumnsEdit_->setPlaceholderText(quesail::trText(QStringLiteral("多个列以逗号分隔，例如 dt, user_id")));

        dorisPartitionEdit_ = new TextInput(optionsCard_);
        dorisPartitionEdit_->setObjectName(QStringLiteral("olapDorisPartitionEdit"));
        dorisPartitionEdit_->setPlaceholderText(
            quesail::trText(QStringLiteral("可选，例如 RANGE(dt) (PARTITION p2025 VALUES LESS THAN ('2026-01-01'))")));

        dorisRandomCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用随机分桶 (DISTRIBUTED BY RANDOM)")), optionsCard_);
        dorisRandomCheck_->setObjectName(QStringLiteral("olapDorisRandomCheck"));

        dorisHashColumnsEdit_ = new TextInput(optionsCard_);
        dorisHashColumnsEdit_->setObjectName(QStringLiteral("olapDorisHashColumnsEdit"));
        dorisHashColumnsEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，留空时默认使用 Key 列作为 HASH 分布列")));

        dorisBucketsSpin_ = new NumberInput(optionsCard_);
        dorisBucketsSpin_->setObjectName(QStringLiteral("olapDorisBucketsSpin"));
        dorisBucketsSpin_->setRange(1, 65536);
        dorisBucketsSpin_->setValue(8);

        dorisReplicationSpin_ = new NumberInput(optionsCard_);
        dorisReplicationSpin_->setObjectName(QStringLiteral("olapDorisReplicationSpin"));
        dorisReplicationSpin_->setRange(1, 32);
        dorisReplicationSpin_->setValue(1);

        optionsForm->addRow(quesail::trText(QStringLiteral("数据模型")), dorisModelSelect_);
        optionsForm->addRow(quesail::trText(QStringLiteral("Key 字段")), dorisKeyColumnsEdit_);
        optionsForm->addRow(QStringLiteral("Partition By"), dorisPartitionEdit_);
        optionsForm->addRow(quesail::trText(QStringLiteral("分布策略")), dorisRandomCheck_);
        optionsForm->addRow(quesail::trText(QStringLiteral("Hash 分桶列")), dorisHashColumnsEdit_);
        optionsForm->addRow(QStringLiteral("Buckets"), dorisBucketsSpin_);
        optionsForm->addRow(QStringLiteral("Replication"), dorisReplicationSpin_);
    }

    leftLayout->addWidget(optionsCard_);
    leftScroll->setWidget(leftContainer);
    mainSplitter->addWidget(leftScroll);

    // Right panel: live DDL preview & validation details
    previewCard_ = new QFrame(mainSplitter);
    previewCard_->setObjectName(QStringLiteral("olapPreviewCard"));
    auto *rightLayout = new QVBoxLayout(previewCard_);
    rightLayout->setContentsMargins(12, 10, 12, 10);
    rightLayout->setSpacing(8);

    previewHeader_ = new QLabel(quesail::trText(QStringLiteral("DDL 实时预览")), previewCard_);
    rightLayout->addWidget(previewHeader_);

    validationDetailLabel_ = new QLabel(previewCard_);
    validationDetailLabel_->setObjectName(QStringLiteral("olapValidationDetail"));
    validationDetailLabel_->setWordWrap(true);
    validationDetailLabel_->setTextFormat(Qt::PlainText);
    validationDetailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rightLayout->addWidget(validationDetailLabel_);

    ddlPreview_ = new SqlReadOnlyView(previewCard_);
    ddlPreview_->setObjectName(QStringLiteral("olapDdlPreview"));
    ddlPreview_->setDatabaseKind(profile_.driver);
    ddlPreview_->setFormattingEnabled(false);
    ddlPreview_->setMinimumWidth(320);
    rightLayout->addWidget(ddlPreview_->withActions(true), 1);

    mainSplitter->addWidget(previewCard_);
    mainSplitter->setSizes({620, 420});
    root->addWidget(mainSplitter, 1);

    // Wire signals
    columnModel_->onKeyFlagsChanged = [this] {
        syncKeysFromColumnModel();
        refreshPreview();
    };
    connect(columnModel_, &QAbstractItemModel::dataChanged, this, [this] { refreshPreview(); });
    connect(columnModel_, &QAbstractItemModel::rowsInserted, this, [this] { refreshPreview(); });
    connect(columnModel_, &QAbstractItemModel::rowsRemoved, this, [this] { refreshPreview(); });
    connect(columnModel_, &QAbstractItemModel::rowsMoved, this, [this] { refreshPreview(); });
    connect(columnModel_, &QAbstractItemModel::modelReset, this, [this] { refreshPreview(); });
    connect(columnsTable_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        updateContextualFieldStates();
    });

    connect(addColumnBtn_, &QToolButton::clicked, this, [this] { addColumn(); });
    connect(removeColumnBtn_, &QToolButton::clicked, this, [this] { removeSelectedColumn(); });
    connect(moveUpBtn_, &QToolButton::clicked, this, [this] { moveSelectedColumn(-1); });
    connect(moveDownBtn_, &QToolButton::clicked, this, [this] { moveSelectedColumn(1); });

    for (auto *input : {databaseEdit_, tableNameEdit_, tableCommentEdit_})
        connect(input, &QLineEdit::textChanged, this, [this] { refreshPreview(); });

    if (isClickHouse()) {
        for (auto *input : {chOrderByEdit_, chPrimaryKeyEdit_, chPartitionByEdit_, chTtlEdit_,
                            chVersionColEdit_, chZooPathEdit_, chReplicaNameEdit_, chSettingsEdit_}) {
            connect(input, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
        }
        connect(chEngineSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            updateContextualFieldStates();
            refreshPreview();
        });
    } else {
        for (auto *input : {dorisKeyColumnsEdit_, dorisPartitionEdit_, dorisHashColumnsEdit_})
            connect(input, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
        connect(dorisModelSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            updateContextualFieldStates();
            refreshPreview();
        });
        connect(dorisRandomCheck_, &QCheckBox::toggled, this, [this] {
            updateContextualFieldStates();
            refreshPreview();
        });
        connect(dorisBucketsSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshPreview(); });
        connect(dorisReplicationSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshPreview(); });
    }

    connect(copySqlBtn_, &QToolButton::clicked, this, [this] {
        if (!cachedSql_.isEmpty())
            QApplication::clipboard()->setText(cachedSql_);
    });
    connect(openQueryBtn_, &QToolButton::clicked, this, [this] {
        if (!cachedSql_.isEmpty())
            emit openInQueryRequested(cachedSql_);
    });
    connect(executeBtn_, &QToolButton::clicked, this, [this] {
        if (!cachedSql_.isEmpty() && !executing_ && !serviceBusy_ && !profile_.readOnly)
            emit executeSqlRequested(cachedSql_);
    });

    // Seed starter columns
    QVector<OlapColumnSpec> starterColumns;
    OlapColumnSpec idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = isClickHouse() ? QStringLiteral("UInt64") : QStringLiteral("BIGINT");
    idCol.isKey = true;
    starterColumns << idCol;

    OlapColumnSpec tsCol;
    tsCol.name = QStringLiteral("created_at");
    tsCol.type = isClickHouse() ? QStringLiteral("DateTime") : QStringLiteral("DATETIME");
    starterColumns << tsCol;

    columnModel_->setColumns(std::move(starterColumns));
    if (isClickHouse())
        chOrderByEdit_->setText(QStringLiteral("id"));
    else
        dorisKeyColumnsEdit_->setText(QStringLiteral("id"));

    bindThemeRefresh(this, [this] { applyPaneTheme(); });
    applyPaneTheme();
    updateContextualFieldStates();
    refreshPreview();
}

OlapTableDesignPane::~OlapTableDesignPane() = default;

bool OlapTableDesignPane::isClickHouse() const {
    return profile_.driver == DatabaseKind::ClickHouse;
}

bool OlapTableDesignPane::isStarRocks() const {
    return profile_.driver == DatabaseKind::StarRocks;
}

QString OlapTableDesignPane::engineLabel() const {
    if (isClickHouse())
        return QStringLiteral("ClickHouse");
    if (isStarRocks())
        return QStringLiteral("StarRocks");
    if (profile_.driver == DatabaseKind::SelectDb)
        return QStringLiteral("SelectDB");
    return QStringLiteral("Apache Doris");
}

QString OlapTableDesignPane::tabTitle() const {
    const QString scope = database.isEmpty() ? engineLabel() : database;
    return scope + QStringLiteral(" · ") + quesail::trText(QStringLiteral("新建表"));
}

void OlapTableDesignPane::focusTableName() {
    if (tableNameEdit_)
        tableNameEdit_->setFocus();
}

void OlapTableDesignPane::setBusy(bool busy) {
    serviceBusy_ = busy;
    updateActionStates();
}

void OlapTableDesignPane::setExecutionState(bool running, const QString &message, bool isError) {
    executing_ = running;
    statusIsError_ = isError;
    if (!message.trimmed().isEmpty()) {
        statusBanner_->setText(message);
        statusBanner_->show();
    } else if (!running) {
        statusBanner_->clear();
        statusBanner_->hide();
    }
    applyPaneTheme();
    updateActionStates();
}

void OlapTableDesignPane::executeCreateSql(const ConnectionProfile &authProfile,
                                           const QString &sql,
                                           std::function<void()> onSuccess) {
    if (sql.trimmed().isEmpty() || executing_ || serviceBusy_)
        return;
    setExecutionState(true, quesail::trText(QStringLiteral("正在执行…")), false);
    const auto token = cancellation();
    connect(this, &QObject::destroyed, this, [token] { token->store(true); });
    QPointer<OlapTableDesignPane> self(this);
    runDatabaseJob(
        this,
        [authProfile, sql, token] {
            const auto db = connectDatabase(authProfile);
            return db->execute(sql, QueryLimits{}, token);
        },
        [self, onSuccess = std::move(onSuccess)](std::optional<QueryResult> result, const QString &error) {
            if (!self)
                return;
            if (!error.isEmpty()) {
                self->setExecutionState(false, quesail::trText(QStringLiteral("执行失败")) + QStringLiteral("：") + error, true);
                return;
            }
            if (!result || !result->error.isEmpty()) {
                const QString msg = result ? result->error : quesail::trText(QStringLiteral("执行失败"));
                self->setExecutionState(false, quesail::trText(QStringLiteral("执行失败")) + QStringLiteral("：") + msg, true);
                return;
            }
            self->setExecutionState(false, quesail::trText(QStringLiteral("执行完成")), false);
            if (onSuccess)
                onSuccess();
        });
}

void OlapTableDesignPane::bindExecution(
    std::function<std::optional<ConnectionProfile>(const QString &)> resolveAuth,
    std::function<void()> onTableCreated,
    std::function<void(const QString &, const QString &)> onOpenQuery) {
    QPointer<OlapTableDesignPane> self(this);
    connect(this, &OlapTableDesignPane::openInQueryRequested, this,
            [self, onOpenQuery = std::move(onOpenQuery)](const QString &sql) {
                if (self && onOpenQuery)
                    onOpenQuery(self->database, sql);
            });
    connect(this, &OlapTableDesignPane::executeSqlRequested, this,
            [self, resolveAuth = std::move(resolveAuth), onTableCreated = std::move(onTableCreated)](const QString &sql) {
                if (!self)
                    return;
                const auto auth = resolveAuth ? resolveAuth(self->profileId) : std::nullopt;
                if (!auth) {
                    self->setExecutionState(false, quesail::trText(QStringLiteral("连接不可用")), true);
                    return;
                }
                self->executeCreateSql(*auth, sql, onTableCreated);
            });
}

QJsonObject OlapTableDesignPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("olapCreateTable")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), databaseEdit_ ? databaseEdit_->text().trimmed() : database},
        {QStringLiteral("tableName"), tableNameEdit_ ? tableNameEdit_->text().trimmed() : QString{}},
    };
}

void OlapTableDesignPane::applyPaneTheme() {
    const auto c = quesail::activeThemeSpec().colors;
    for (QFrame *card : {basicCard_, columnsCard_, optionsCard_, previewCard_})
        styleOlapCard(card);
    if (contextLabel_)
        contextLabel_->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0; font-weight:600;")
                                         .arg(c.textPrimary));
    if (colTitle_)
        colTitle_->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;")
                                     .arg(c.textPrimary));
    if (previewHeader_)
        previewHeader_->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;")
                                          .arg(c.textPrimary));
    if (validationDetailLabel_) {
        validationDetailLabel_->setStyleSheet(
            QStringLiteral("color:%1; background:transparent; border:0;")
                .arg(validationValid_ ? c.textSecondary : c.danger));
    }
    if (statusBanner_ && !statusBanner_->text().isEmpty()) {
        const QString bg = statusIsError_ ? c.badgeProdBg : c.badgeDevBg;
        const QString fg = statusIsError_ ? c.badgeProdFg : c.badgeDevFg;
        statusBanner_->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:5px; padding:6px 10px; }")
                .arg(bg, fg));
    }
    if (validationBadge_ && !validationKind_.isEmpty())
        styleOlapBadge(validationBadge_, validationBadge_->text(), validationKind_);
}

void OlapTableDesignPane::populateClickHouseEngineSelect() {
    const QSignalBlocker blocker(chEngineSelect_);
    chEngineSelect_->clear();
    const ClickHouseEngine engines[] = {
        ClickHouseEngine::MergeTree,
        ClickHouseEngine::ReplacingMergeTree,
        ClickHouseEngine::SummingMergeTree,
        ClickHouseEngine::AggregatingMergeTree,
        ClickHouseEngine::CollapsingMergeTree,
        ClickHouseEngine::ReplicatedMergeTree,
    };
    for (const auto engine : engines)
        chEngineSelect_->addItem(clickHouseEngineName(engine), static_cast<int>(engine));
}

void OlapTableDesignPane::populateDorisModelSelect() {
    const QSignalBlocker blocker(dorisModelSelect_);
    dorisModelSelect_->clear();
    dorisModelSelect_->addItem(quesail::trText(QStringLiteral("Duplicate Key (明细模型)")),
                               static_cast<int>(DorisModelKind::Duplicate));
    dorisModelSelect_->addItem(quesail::trText(QStringLiteral("Aggregate Key (聚合模型)")),
                               static_cast<int>(DorisModelKind::Aggregate));
    dorisModelSelect_->addItem(quesail::trText(QStringLiteral("Unique Key (主键更新模型)")),
                               static_cast<int>(DorisModelKind::Unique));
    if (isStarRocks()) {
        dorisModelSelect_->addItem(quesail::trText(QStringLiteral("Primary Key (StarRocks 主键模型)")),
                                   static_cast<int>(DorisModelKind::PrimaryKey));
    }
}

void OlapTableDesignPane::updateContextualFieldStates() {
    const int row = columnsTable_->currentIndex().row();
    const int rowCount = columnModel_->rowCount();
    removeColumnBtn_->setEnabled(row >= 0 && row < rowCount);
    moveUpBtn_->setEnabled(row > 0);
    moveDownBtn_->setEnabled(row >= 0 && row + 1 < rowCount);

    if (isClickHouse()) {
        const auto engine = static_cast<ClickHouseEngine>(chEngineSelect_->currentData().toInt());
        const bool needsVersionOrSign = (engine == ClickHouseEngine::ReplacingMergeTree ||
                                         engine == ClickHouseEngine::CollapsingMergeTree);
        const bool isReplicated = (engine == ClickHouseEngine::ReplicatedMergeTree);
        chVersionColEdit_->setEnabled(needsVersionOrSign);
        chZooPathEdit_->setEnabled(isReplicated);
        chReplicaNameEdit_->setEnabled(isReplicated);
    } else {
        dorisHashColumnsEdit_->setEnabled(!dorisRandomCheck_->isChecked());
    }
}

void OlapTableDesignPane::updateActionStates() {
    const bool valid = validationValid_ && !cachedSql_.isEmpty();
    copySqlBtn_->setEnabled(valid);
    openQueryBtn_->setEnabled(valid);
    executeBtn_->setEnabled(valid && !executing_ && !serviceBusy_ && !profile_.readOnly);
}

void OlapTableDesignPane::addColumn() {
    OlapColumnSpec spec;
    spec.name = QStringLiteral("col_%1").arg(columnModel_->rowCount() + 1);
    spec.type = isClickHouse() ? QStringLiteral("String") : QStringLiteral("VARCHAR(128)");
    const int row = columnModel_->appendColumn(spec);
    columnsTable_->selectRow(row);
    updateContextualFieldStates();
    refreshPreview();
}

void OlapTableDesignPane::removeSelectedColumn() {
    const int row = columnsTable_->currentIndex().row();
    if (row < 0)
        return;
    columnModel_->removeRowAt(row);
    syncKeysFromColumnModel();
    if (columnModel_->rowCount() > 0)
        columnsTable_->selectRow(qMin(row, columnModel_->rowCount() - 1));
    updateContextualFieldStates();
    refreshPreview();
}

void OlapTableDesignPane::moveSelectedColumn(int delta) {
    const int row = columnsTable_->currentIndex().row();
    if (!columnModel_->moveRowBy(row, delta))
        return;
    columnsTable_->selectRow(row + delta);
    syncKeysFromColumnModel();
    updateContextualFieldStates();
    refreshPreview();
}

void OlapTableDesignPane::syncKeysFromColumnModel() {
    if (syncing_)
        return;
    syncing_ = true;
    QStringList checkedKeys;
    for (const auto &col : columnModel_->columns()) {
        if (col.isKey && !col.name.trimmed().isEmpty())
            checkedKeys << col.name.trimmed();
    }
    const QString joined = checkedKeys.join(QStringLiteral(", "));
    if (isClickHouse()) {
        const QSignalBlocker blocker(chOrderByEdit_);
        chOrderByEdit_->setText(joined);
    } else {
        const QSignalBlocker blocker(dorisKeyColumnsEdit_);
        dorisKeyColumnsEdit_->setText(joined);
    }
    syncing_ = false;
}

ClickHouseTableSpec OlapTableDesignPane::currentClickHouseSpec() const {
    ClickHouseTableSpec spec;
    spec.database = databaseEdit_->text().trimmed();
    spec.tableName = tableNameEdit_->text().trimmed();
    spec.comment = tableCommentEdit_->text();
    spec.engine = static_cast<ClickHouseEngine>(chEngineSelect_->currentData().toInt());
    spec.columns = columnModel_->columns();
    spec.orderBy = splitCommaList(chOrderByEdit_->text());
    spec.primaryKey = chPrimaryKeyEdit_->text().trimmed();
    spec.partitionBy = chPartitionByEdit_->text().trimmed();
    spec.ttlExpr = chTtlEdit_->text().trimmed();
    spec.replacingVersionCol = chVersionColEdit_->text().trimmed();
    spec.replicatedZooPath = chZooPathEdit_->text().trimmed();
    spec.replicatedReplicaName = chReplicaNameEdit_->text().trimmed();
    spec.settings = parseClickHouseSettings(chSettingsEdit_->text());
    return spec;
}

DorisTableSpec OlapTableDesignPane::currentDorisSpec() const {
    DorisTableSpec spec;
    spec.database = databaseEdit_->text().trimmed();
    spec.tableName = tableNameEdit_->text().trimmed();
    spec.comment = tableCommentEdit_->text();
    spec.starRocks = isStarRocks();
    spec.modelKind = static_cast<DorisModelKind>(dorisModelSelect_->currentData().toInt());
    spec.columns = columnModel_->columns();
    spec.keyColumns = splitCommaList(dorisKeyColumnsEdit_->text());
    spec.partitionByRangeOrList = dorisPartitionEdit_->text().trimmed();
    spec.distributedRandom = dorisRandomCheck_->isChecked();
    spec.distributedHashColumns = splitCommaList(dorisHashColumnsEdit_->text());
    spec.buckets = dorisBucketsSpin_->value();
    spec.replicationNum = dorisReplicationSpin_->value();
    return spec;
}

void OlapTableDesignPane::refreshPreview() {
    QStringList errors;
    QString sql;
    if (isClickHouse()) {
        const auto spec = currentClickHouseSpec();
        errors = validateClickHouseTableSpec(spec);
        if (errors.isEmpty())
            sql = buildClickHouseCreateTableSql(spec);
    } else {
        const auto spec = currentDorisSpec();
        errors = validateDorisTableSpec(spec);
        if (errors.isEmpty())
            sql = buildDorisCreateTableSql(spec);
    }

    cachedSql_ = sql;
    const bool valid = errors.isEmpty() && !sql.isEmpty();
    validationValid_ = valid;
    applyValidationBadge(valid, errors.size(), errors);

    if (valid) {
        ddlPreview_->setSourceSql(sql);
    } else {
        QStringList commentLines;
        commentLines << quesail::trText(QStringLiteral("-- 当前设计未通过校验，请检查以下项目："));
        for (const QString &err : errors)
            commentLines << QStringLiteral("-- • ") + err;
        ddlPreview_->setSourceSql(commentLines.join(QLatin1Char('\n')));
    }
    updateActionStates();
}

void OlapTableDesignPane::applyValidationBadge(bool valid, int errorCount, const QStringList &errors) {
    const auto c = quesail::activeThemeSpec().colors;
    if (valid) {
        validationKind_ = QStringLiteral("success");
        styleOlapBadge(validationBadge_, quesail::trText(QStringLiteral("校验通过")), validationKind_);
        validationDetailLabel_->setStyleSheet(
            QStringLiteral("color:%1; background:transparent; border:0;").arg(c.textSecondary));
        validationDetailLabel_->setText(quesail::trText(QStringLiteral("DDL 结构与约束校验通过，可复制或确认生成。")));
        return;
    }

    validationKind_ = QStringLiteral("danger");
    styleOlapBadge(validationBadge_,
                   quesail::trText(QStringLiteral("待修正 (%1)")).arg(errorCount),
                   validationKind_);
    validationDetailLabel_->setStyleSheet(
        QStringLiteral("color:%1; background:transparent; border:0;").arg(c.danger));
    validationDetailLabel_->setText(errors.first());
}
