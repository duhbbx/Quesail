#include "olap_designer_dialog.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "editor.hpp"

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
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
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

void updateBadgeAppearance(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("danger") || kind == QLatin1String("prod")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("warning") || kind == QLatin1String("test")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("success") || kind == QLatin1String("dev")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:2px 10px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

} // namespace

class OlapDesignerDialog::ColumnTableModel final : public QAbstractTableModel {
public:
    explicit ColumnTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setClickHouseMode(bool clickHouse) {
        if (clickHouseMode_ == clickHouse)
            return;
        clickHouseMode_ = clickHouse;
        emit headerDataChanged(Qt::Horizontal, kColExtra, kColExtra);
        if (!columns_.isEmpty())
            emit dataChanged(index(0, kColExtra), index(columns_.size() - 1, kColExtra));
    }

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
        case kColName:
            return quesail::trText(QStringLiteral("列名"));
        case kColType:
            return quesail::trText(QStringLiteral("数据类型"));
        case kColNullable:
            return quesail::trText(QStringLiteral("可空"));
        case kColIsKey:
            return quesail::trText(QStringLiteral("键列"));
        case kColDefault:
            return quesail::trText(QStringLiteral("默认值"));
        case kColExtra:
            return clickHouseMode_ ? quesail::trText(QStringLiteral("压缩编码 (CODEC)"))
                                   : quesail::trText(QStringLiteral("聚合类型"));
        case kColComment:
            return quesail::trText(QStringLiteral("注释"));
        default:
            return {};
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
        if (index.column() == kColNullable) {
            if (role == Qt::CheckStateRole)
                return col.nullable ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (index.column() == kColIsKey) {
            if (role == Qt::CheckStateRole)
                return col.isKey ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role != Qt::DisplayRole && role != Qt::EditRole)
            return {};
        switch (index.column()) {
        case kColName:
            return col.name;
        case kColType:
            return col.type;
        case kColDefault:
            return col.defaultExpr;
        case kColExtra:
            return clickHouseMode_ ? col.codec : col.aggregateKind;
        case kColComment:
            return col.comment;
        default:
            return {};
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

OlapDesignerDialog::OlapDesignerDialog(DatabaseKind initialDialect, QWidget *parent)
    : QDialog(parent) {
    setObjectName(QStringLiteral("olapDesignerDialog"));
    setWindowTitle(QStringLiteral("OLAP 原生建表设计器"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(1080, 760);
    setMinimumSize(880, 620);
    applyTheme(this);

    const auto p = themePalette(currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // Top bar: Dialect switcher + validation badge
    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(10);

    dialectTabs_ = new QTabBar(this);
    dialectTabs_->setObjectName(QStringLiteral("olapDialectTabs"));
    dialectTabs_->setExpanding(false);
    dialectTabs_->addTab(QStringLiteral("ClickHouse"));
    dialectTabs_->addTab(QStringLiteral("Apache Doris"));
    dialectTabs_->addTab(QStringLiteral("StarRocks"));
    headerRow->addWidget(dialectTabs_);
    headerRow->addStretch();

    validationBadge_ = makeBadgeLabel(QStringLiteral("校验中"), QStringLiteral("warning"), this);
    validationBadge_->setObjectName(QStringLiteral("olapValidationBadge"));
    headerRow->addWidget(validationBadge_);
    root->addLayout(headerRow);

    // Main horizontal splitter: left designer form + columns, right live DDL preview
    auto *mainSplitter = new QSplitter(Qt::Horizontal, this);
    mainSplitter->setObjectName(QStringLiteral("olapMainSplitter"));
    mainSplitter->setChildrenCollapsible(false);

    // Left panel
    auto *leftContainer = new QWidget(mainSplitter);
    auto *leftLayout = new QVBoxLayout(leftContainer);
    leftLayout->setContentsMargins(0, 0, 6, 0);
    leftLayout->setSpacing(10);

    // Common table metadata card
    auto *basicCard = new QFrame(leftContainer);
    basicCard->setObjectName(QStringLiteral("olapBasicCard"));
    styleCardPanel(basicCard, currentThemeMode());
    auto *basicForm = new QFormLayout(basicCard);
    basicForm->setContentsMargins(12, 10, 12, 10);
    basicForm->setHorizontalSpacing(14);
    basicForm->setVerticalSpacing(7);
    basicForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    databaseEdit_ = new TextInput(basicCard);
    databaseEdit_->setObjectName(QStringLiteral("olapDatabaseEdit"));
    databaseEdit_->setPlaceholderText(QStringLiteral("可选，例如 analytics"));

    tableNameEdit_ = new TextInput(basicCard);
    tableNameEdit_->setObjectName(QStringLiteral("olapTableNameEdit"));
    tableNameEdit_->setPlaceholderText(QStringLiteral("必填，例如 user_events"));

    tableCommentEdit_ = new TextInput(basicCard);
    tableCommentEdit_->setObjectName(QStringLiteral("olapTableCommentEdit"));
    tableCommentEdit_->setPlaceholderText(QStringLiteral("可选表注释"));

    basicForm->addRow(QStringLiteral("数据库"), databaseEdit_);
    basicForm->addRow(QStringLiteral("表名称"), tableNameEdit_);
    basicForm->addRow(QStringLiteral("表注释"), tableCommentEdit_);
    leftLayout->addWidget(basicCard);

    // Column editor card
    auto *columnsCard = new QFrame(leftContainer);
    columnsCard->setObjectName(QStringLiteral("olapColumnsCard"));
    styleCardPanel(columnsCard, currentThemeMode());
    auto *columnsLayout = new QVBoxLayout(columnsCard);
    columnsLayout->setContentsMargins(12, 10, 12, 10);
    columnsLayout->setSpacing(7);

    auto *colToolbar = new QHBoxLayout;
    colToolbar->setSpacing(6);
    auto *colTitle = new QLabel(QStringLiteral("字段定义"), columnsCard);
    colTitle->setStyleSheet(QStringLiteral("font-weight:600; background:transparent; border:0;"));
    addColumnBtn_ = new Button(QStringLiteral("添加字段"), QStringLiteral("olapAddColumn"), QuickActionIcon::Add, columnsCard);
    removeColumnBtn_ = new Button(QStringLiteral("删除字段"), QStringLiteral("olapRemoveColumn"), QuickActionIcon::Remove, columnsCard);
    moveUpBtn_ = new Button(QStringLiteral("上移"), QStringLiteral("olapMoveColumnUp"), QuickActionIcon::Up, columnsCard);
    moveDownBtn_ = new Button(QStringLiteral("下移"), QStringLiteral("olapMoveColumnDown"), QuickActionIcon::Down, columnsCard);
    colToolbar->addWidget(colTitle);
    colToolbar->addStretch();
    colToolbar->addWidget(addColumnBtn_);
    colToolbar->addWidget(removeColumnBtn_);
    colToolbar->addWidget(moveUpBtn_);
    colToolbar->addWidget(moveDownBtn_);
    columnsLayout->addLayout(colToolbar);

    columnModel_ = new ColumnTableModel(this);
    columnsTable_ = new QTableView(columnsCard);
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
    leftLayout->addWidget(columnsCard, 1);

    // Dialect-specific options card (stacked)
    auto *optionsCard = new QFrame(leftContainer);
    optionsCard->setObjectName(QStringLiteral("olapOptionsCard"));
    styleCardPanel(optionsCard, currentThemeMode());
    auto *optionsOuter = new QVBoxLayout(optionsCard);
    optionsOuter->setContentsMargins(12, 10, 12, 10);
    optionsOuter->setSpacing(6);

    optionsStack_ = new QStackedWidget(optionsCard);
    optionsStack_->setObjectName(QStringLiteral("olapOptionsStack"));

    // Page 0: ClickHouse options
    auto *chPage = new QWidget(optionsStack_);
    auto *chForm = new QFormLayout(chPage);
    chForm->setContentsMargins(0, 0, 0, 0);
    chForm->setHorizontalSpacing(14);
    chForm->setVerticalSpacing(7);
    chForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    chEngineSelect_ = new Select(chPage);
    chEngineSelect_->setObjectName(QStringLiteral("olapChEngineSelect"));
    populateClickHouseEngineSelect();

    chOrderByEdit_ = new TextInput(chPage);
    chOrderByEdit_->setObjectName(QStringLiteral("olapChOrderByEdit"));
    chOrderByEdit_->setPlaceholderText(QStringLiteral("必填，多个列以逗号分隔，例如 id, created_at"));

    chPrimaryKeyEdit_ = new TextInput(chPage);
    chPrimaryKeyEdit_->setObjectName(QStringLiteral("olapChPrimaryKeyEdit"));
    chPrimaryKeyEdit_->setPlaceholderText(QStringLiteral("可选，默认与 ORDER BY 前缀一致"));

    chPartitionByEdit_ = new TextInput(chPage);
    chPartitionByEdit_->setObjectName(QStringLiteral("olapChPartitionByEdit"));
    chPartitionByEdit_->setPlaceholderText(QStringLiteral("可选，例如 toYYYYMM(created_at)"));

    chTtlEdit_ = new TextInput(chPage);
    chTtlEdit_->setObjectName(QStringLiteral("olapChTtlEdit"));
    chTtlEdit_->setPlaceholderText(QStringLiteral("可选，例如 created_at + INTERVAL 90 DAY DELETE"));

    chVersionColEdit_ = new TextInput(chPage);
    chVersionColEdit_->setObjectName(QStringLiteral("olapChVersionColEdit"));
    chVersionColEdit_->setPlaceholderText(QStringLiteral("ReplacingMergeTree 版本列或 Collapsing 符号列"));

    chZooPathEdit_ = new TextInput(chPage);
    chZooPathEdit_->setObjectName(QStringLiteral("olapChZooPathEdit"));
    chZooPathEdit_->setPlaceholderText(QStringLiteral("例如 /clickhouse/tables/{shard}/events"));

    chReplicaNameEdit_ = new TextInput(chPage);
    chReplicaNameEdit_->setObjectName(QStringLiteral("olapChReplicaNameEdit"));
    chReplicaNameEdit_->setPlaceholderText(QStringLiteral("例如 {replica}"));

    chSettingsEdit_ = new TextInput(chPage);
    chSettingsEdit_->setObjectName(QStringLiteral("olapChSettingsEdit"));
    chSettingsEdit_->setPlaceholderText(QStringLiteral("可选，例如 index_granularity=8192"));

    chForm->addRow(QStringLiteral("表引擎"), chEngineSelect_);
    chForm->addRow(QStringLiteral("Order By"), chOrderByEdit_);
    chForm->addRow(QStringLiteral("Primary Key"), chPrimaryKeyEdit_);
    chForm->addRow(QStringLiteral("Partition By"), chPartitionByEdit_);
    chForm->addRow(QStringLiteral("TTL"), chTtlEdit_);
    chForm->addRow(QStringLiteral("版本/符号列"), chVersionColEdit_);
    chForm->addRow(QStringLiteral("ZooKeeper 路径"), chZooPathEdit_);
    chForm->addRow(QStringLiteral("副本名称"), chReplicaNameEdit_);
    chForm->addRow(QStringLiteral("SETTINGS"), chSettingsEdit_);

    // Page 1: Doris / StarRocks options
    auto *dorisPage = new QWidget(optionsStack_);
    auto *dorisForm = new QFormLayout(dorisPage);
    dorisForm->setContentsMargins(0, 0, 0, 0);
    dorisForm->setHorizontalSpacing(14);
    dorisForm->setVerticalSpacing(7);
    dorisForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    dorisModelSelect_ = new Select(dorisPage);
    dorisModelSelect_->setObjectName(QStringLiteral("olapDorisModelSelect"));

    dorisKeyColumnsEdit_ = new TextInput(dorisPage);
    dorisKeyColumnsEdit_->setObjectName(QStringLiteral("olapDorisKeyColumnsEdit"));
    dorisKeyColumnsEdit_->setPlaceholderText(QStringLiteral("多个列以逗号分隔，例如 dt, user_id"));

    dorisPartitionEdit_ = new TextInput(dorisPage);
    dorisPartitionEdit_->setObjectName(QStringLiteral("olapDorisPartitionEdit"));
    dorisPartitionEdit_->setPlaceholderText(QStringLiteral("可选，例如 RANGE(dt) (PARTITION p2025 VALUES LESS THAN ('2026-01-01'))"));

    dorisRandomCheck_ = new CheckBox(QStringLiteral("使用随机分桶 (DISTRIBUTED BY RANDOM)"), dorisPage);
    dorisRandomCheck_->setObjectName(QStringLiteral("olapDorisRandomCheck"));

    dorisHashColumnsEdit_ = new TextInput(dorisPage);
    dorisHashColumnsEdit_->setObjectName(QStringLiteral("olapDorisHashColumnsEdit"));
    dorisHashColumnsEdit_->setPlaceholderText(QStringLiteral("可选，留空时默认使用 Key 列作为 HASH 分布列"));

    dorisBucketsSpin_ = new NumberInput(dorisPage);
    dorisBucketsSpin_->setObjectName(QStringLiteral("olapDorisBucketsSpin"));
    dorisBucketsSpin_->setRange(1, 65536);
    dorisBucketsSpin_->setValue(8);

    dorisReplicationSpin_ = new NumberInput(dorisPage);
    dorisReplicationSpin_->setObjectName(QStringLiteral("olapDorisReplicationSpin"));
    dorisReplicationSpin_->setRange(1, 32);
    dorisReplicationSpin_->setValue(1);

    dorisForm->addRow(QStringLiteral("数据模型"), dorisModelSelect_);
    dorisForm->addRow(QStringLiteral("Key 字段"), dorisKeyColumnsEdit_);
    dorisForm->addRow(QStringLiteral("Partition By"), dorisPartitionEdit_);
    dorisForm->addRow(QStringLiteral("分布策略"), dorisRandomCheck_);
    dorisForm->addRow(QStringLiteral("Hash 分桶列"), dorisHashColumnsEdit_);
    dorisForm->addRow(QStringLiteral("Buckets"), dorisBucketsSpin_);
    dorisForm->addRow(QStringLiteral("Replication"), dorisReplicationSpin_);

    optionsStack_->addWidget(chPage);
    optionsStack_->addWidget(dorisPage);
    optionsOuter->addWidget(optionsStack_);
    leftLayout->addWidget(optionsCard);

    mainSplitter->addWidget(leftContainer);

    // Right panel: live DDL preview & validation details
    auto *rightCard = new QFrame(mainSplitter);
    rightCard->setObjectName(QStringLiteral("olapPreviewCard"));
    styleCardPanel(rightCard, currentThemeMode());
    auto *rightLayout = new QVBoxLayout(rightCard);
    rightLayout->setContentsMargins(12, 10, 12, 10);
    rightLayout->setSpacing(8);

    auto *previewHeader = new QLabel(QStringLiteral("DDL 实时预览"), rightCard);
    previewHeader->setStyleSheet(QStringLiteral("font-weight:600; background:transparent; border:0;"));
    rightLayout->addWidget(previewHeader);

    validationDetailLabel_ = new QLabel(rightCard);
    validationDetailLabel_->setObjectName(QStringLiteral("olapValidationDetail"));
    validationDetailLabel_->setWordWrap(true);
    validationDetailLabel_->setTextFormat(Qt::PlainText);
    validationDetailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    validationDetailLabel_->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));
    rightLayout->addWidget(validationDetailLabel_);

    ddlPreview_ = new SqlReadOnlyView(rightCard);
    ddlPreview_->setObjectName(QStringLiteral("olapDdlPreview"));
    ddlPreview_->setDatabaseKind(DatabaseKind::ClickHouse);
    ddlPreview_->setFormattingEnabled(false);
    ddlPreview_->setMinimumWidth(340);
    rightLayout->addWidget(ddlPreview_->withActions(true), 1);

    mainSplitter->addWidget(rightCard);
    mainSplitter->setSizes({620, 420});
    root->addWidget(mainSplitter, 1);

    // Footer buttons (no ellipses anywhere)
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    copySqlBtn_ = new PushButton(QStringLiteral("复制 DDL"), this);
    copySqlBtn_->setObjectName(QStringLiteral("olapCopySqlButton"));
    copySqlBtn_->setAutoDefault(false);

    closeBtn_ = new PushButton(QStringLiteral("关闭"), this);
    closeBtn_->setObjectName(QStringLiteral("olapCloseButton"));
    closeBtn_->setAutoDefault(false);

    confirmBtn_ = new PushButton(QStringLiteral("确认"), this);
    confirmBtn_->setObjectName(QStringLiteral("olapConfirmButton"));
    confirmBtn_->setProperty("primary", true);
    confirmBtn_->setDefault(true);

    footer->addWidget(copySqlBtn_);
    footer->addStretch();
    footer->addWidget(closeBtn_);
    footer->addWidget(confirmBtn_);
    root->addLayout(footer);

    // Wire signals
    connect(dialectTabs_, &QTabBar::currentChanged, this, [this](int index) {
        setDialect(static_cast<DialectTab>(qBound(0, index, 2)));
    });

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

    for (auto *input : {databaseEdit_, tableNameEdit_, tableCommentEdit_, chOrderByEdit_, chPrimaryKeyEdit_,
                        chPartitionByEdit_, chTtlEdit_, chVersionColEdit_, chZooPathEdit_, chReplicaNameEdit_,
                        chSettingsEdit_, dorisKeyColumnsEdit_, dorisPartitionEdit_, dorisHashColumnsEdit_}) {
        connect(input, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    }

    connect(chEngineSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateContextualFieldStates();
        refreshPreview();
    });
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

    connect(copySqlBtn_, &QPushButton::clicked, this, [this] {
        if (!cachedSql_.isEmpty())
            QApplication::clipboard()->setText(cachedSql_);
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(confirmBtn_, &QPushButton::clicked, this, &QDialog::accept);

    // Seed initial starter columns
    QVector<OlapColumnSpec> starterColumns;
    OlapColumnSpec idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = (initialDialect == DatabaseKind::Doris || initialDialect == DatabaseKind::SelectDb ||
                  initialDialect == DatabaseKind::StarRocks)
                     ? QStringLiteral("BIGINT")
                     : QStringLiteral("UInt64");
    idCol.isKey = true;
    starterColumns << idCol;

    OlapColumnSpec tsCol;
    tsCol.name = QStringLiteral("created_at");
    tsCol.type = QStringLiteral("DateTime");
    starterColumns << tsCol;

    columnModel_->setColumns(std::move(starterColumns));
    chOrderByEdit_->setText(QStringLiteral("id"));
    dorisKeyColumnsEdit_->setText(QStringLiteral("id"));

    DialectTab initialTab = DialectTab::ClickHouse;
    if (initialDialect == DatabaseKind::Doris || initialDialect == DatabaseKind::SelectDb)
        initialTab = DialectTab::Doris;
    else if (initialDialect == DatabaseKind::StarRocks)
        initialTab = DialectTab::StarRocks;

    {
        const QSignalBlocker blocker(dialectTabs_);
        dialectTabs_->setCurrentIndex(static_cast<int>(initialTab));
    }
    setDialect(initialTab);
}

OlapDesignerDialog::~OlapDesignerDialog() = default;

QString OlapDesignerDialog::generatedSql() const {
    return cachedSql_;
}

OlapDesignerDialog::DialectTab OlapDesignerDialog::currentDialect() const {
    return static_cast<DialectTab>(qBound(0, dialectTabs_->currentIndex(), 2));
}

void OlapDesignerDialog::populateClickHouseEngineSelect() {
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

void OlapDesignerDialog::populateDorisModelSelect(bool starRocks) {
    const int previousValue = dorisModelSelect_->currentData().isValid()
                                  ? dorisModelSelect_->currentData().toInt()
                                  : static_cast<int>(DorisModelKind::Duplicate);
    const QSignalBlocker blocker(dorisModelSelect_);
    dorisModelSelect_->clear();
    dorisModelSelect_->addItem(QStringLiteral("Duplicate Key (明细模型)"),
                               static_cast<int>(DorisModelKind::Duplicate));
    dorisModelSelect_->addItem(QStringLiteral("Aggregate Key (聚合模型)"),
                               static_cast<int>(DorisModelKind::Aggregate));
    dorisModelSelect_->addItem(QStringLiteral("Unique Key (主键更新模型)"),
                               static_cast<int>(DorisModelKind::Unique));
    if (starRocks) {
        dorisModelSelect_->addItem(QStringLiteral("Primary Key (StarRocks 主键模型)"),
                                   static_cast<int>(DorisModelKind::PrimaryKey));
    }
    const int targetValue = (!starRocks && previousValue == static_cast<int>(DorisModelKind::PrimaryKey))
                                ? static_cast<int>(DorisModelKind::Unique)
                                : previousValue;
    const int idx = dorisModelSelect_->findData(targetValue);
    dorisModelSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void OlapDesignerDialog::setDialect(DialectTab dialect) {
    const bool isClickHouse = (dialect == DialectTab::ClickHouse);
    const bool isStarRocks = (dialect == DialectTab::StarRocks);
    optionsStack_->setCurrentIndex(isClickHouse ? 0 : 1);
    columnModel_->setClickHouseMode(isClickHouse);
    if (!isClickHouse)
        populateDorisModelSelect(isStarRocks);
    ddlPreview_->setDatabaseKind(isClickHouse ? DatabaseKind::ClickHouse
                                              : (isStarRocks ? DatabaseKind::StarRocks : DatabaseKind::Doris));
    updateContextualFieldStates();
    refreshPreview();
}

void OlapDesignerDialog::updateContextualFieldStates() {
    const int row = columnsTable_->currentIndex().row();
    const int rowCount = columnModel_->rowCount();
    removeColumnBtn_->setEnabled(row >= 0 && row < rowCount);
    moveUpBtn_->setEnabled(row > 0);
    moveDownBtn_->setEnabled(row >= 0 && row + 1 < rowCount);

    if (currentDialect() == DialectTab::ClickHouse) {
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

void OlapDesignerDialog::addColumn() {
    OlapColumnSpec spec;
    spec.name = QStringLiteral("col_%1").arg(columnModel_->rowCount() + 1);
    spec.type = currentDialect() == DialectTab::ClickHouse ? QStringLiteral("String")
                                                           : QStringLiteral("VARCHAR(128)");
    const int row = columnModel_->appendColumn(spec);
    columnsTable_->selectRow(row);
    updateContextualFieldStates();
    refreshPreview();
}

void OlapDesignerDialog::removeSelectedColumn() {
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

void OlapDesignerDialog::moveSelectedColumn(int delta) {
    const int row = columnsTable_->currentIndex().row();
    if (!columnModel_->moveRowBy(row, delta))
        return;
    columnsTable_->selectRow(row + delta);
    syncKeysFromColumnModel();
    updateContextualFieldStates();
    refreshPreview();
}

void OlapDesignerDialog::syncKeysFromColumnModel() {
    if (syncing_)
        return;
    syncing_ = true;
    QStringList checkedKeys;
    for (const auto &col : columnModel_->columns()) {
        if (col.isKey && !col.name.trimmed().isEmpty())
            checkedKeys << col.name.trimmed();
    }
    const QString joined = checkedKeys.join(QStringLiteral(", "));
    if (currentDialect() == DialectTab::ClickHouse) {
        const QSignalBlocker blocker(chOrderByEdit_);
        chOrderByEdit_->setText(joined);
    } else {
        const QSignalBlocker blocker(dorisKeyColumnsEdit_);
        dorisKeyColumnsEdit_->setText(joined);
    }
    syncing_ = false;
}

ClickHouseTableSpec OlapDesignerDialog::currentClickHouseSpec() const {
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

DorisTableSpec OlapDesignerDialog::currentDorisSpec() const {
    DorisTableSpec spec;
    spec.database = databaseEdit_->text().trimmed();
    spec.tableName = tableNameEdit_->text().trimmed();
    spec.comment = tableCommentEdit_->text();
    spec.starRocks = (currentDialect() == DialectTab::StarRocks);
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

void OlapDesignerDialog::refreshPreview() {
    QStringList errors;
    QString sql;
    if (currentDialect() == DialectTab::ClickHouse) {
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
    applyValidationBadge(valid, errors.size(), errors);

    if (valid) {
        ddlPreview_->setSourceSql(sql);
    } else {
        QStringList commentLines;
        commentLines << QStringLiteral("-- 当前设计未通过校验，请检查以下项目：");
        for (const QString &err : errors)
            commentLines << QStringLiteral("-- • ") + err;
        ddlPreview_->setSourceSql(commentLines.join(QLatin1Char('\n')));
    }

    copySqlBtn_->setEnabled(valid);
    confirmBtn_->setEnabled(valid);
}

void OlapDesignerDialog::applyValidationBadge(bool valid, int errorCount, const QStringList &errors) {
    const auto p = themePalette(currentThemeMode());
    if (valid) {
        updateBadgeAppearance(validationBadge_, QStringLiteral("校验通过"), QStringLiteral("success"));
        validationDetailLabel_->setStyleSheet(
            QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));
        validationDetailLabel_->setText(QStringLiteral("DDL 结构与约束校验通过，可复制或确认生成。"));
        return;
    }

    updateBadgeAppearance(validationBadge_,
                          quesail::trText(QStringLiteral("待修正 (%1)")).arg(errorCount),
                          QStringLiteral("danger"));
    validationDetailLabel_->setStyleSheet(
        QStringLiteral("color:%1; background:transparent; border:0;").arg(p.danger));
    validationDetailLabel_->setText(errors.first());
}
