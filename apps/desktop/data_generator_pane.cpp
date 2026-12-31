#include "data_generator_pane.hpp"
#include "data_generator_turbo_bar.hpp"
#include <QElapsedTimer>
#include "scope_catalog_service.hpp"
#include "data_generator_multi_table.hpp"
#include "data_generator_rule_helpers.hpp"

#include "background_job.hpp"
#include "task_tracker.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quick_action_icons.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/er_model.hpp"
#include "quesail/generation_configuration.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/result_export.hpp"
#include "quesail/search_index.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCompleter>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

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

QString distLabelForKey(const QString &key) {
    if (key == QLatin1String("偏低"))
        return quesail::trText(QStringLiteral("偏低"));
    if (key == QLatin1String("偏高"))
        return quesail::trText(QStringLiteral("偏高"));
    if (key == QLatin1String("钟形"))
        return quesail::trText(QStringLiteral("钟形"));
    return quesail::trText(QStringLiteral("均匀"));
}

QString itemKeyOrText(const QTableWidgetItem *item) {
    if (!item)
        return {};
    const QString key = item->data(Qt::UserRole).toString().trimmed();
    return key.isEmpty() ? item->text().trimmed() : key;
}

class DataGeneratorFieldDelegate final : public QStyledItemDelegate {
public:
    DataGeneratorFieldDelegate(QObject *parent, std::function<bool()> isRelationalLoaded)
        : QStyledItemDelegate(parent), isRelationalLoaded_(std::move(isRelationalLoaded)) {}

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        if (!isComboColumn(index.column())) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QWidget *widget = opt.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        const QString text = opt.text;
        const QRect styleTextRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
        opt.text.clear();
        opt.features &= ~QStyleOptionViewItem::HasDisplay;
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

        const auto spec = quesail::activeThemeSpec();
        const bool enabled = opt.state & QStyle::State_Enabled;
        const bool selected = opt.state & QStyle::State_Selected;
        const bool active = opt.state & QStyle::State_Active;
        const QRect chevronRect(opt.rect.right() - 18, opt.rect.top(), 14, opt.rect.height());
        QRect textRect = styleTextRect.isValid() ? styleTextRect : opt.rect.adjusted(6, 0, -6, 0);
        if (textRect.left() < opt.rect.left() + 4)
            textRect.setLeft(opt.rect.left() + 6);
        textRect.setRight(std::min(textRect.right(), chevronRect.left() - 4));
        if (!text.isEmpty() && textRect.width() > 4) {
            painter->save();
            painter->setFont(opt.font);
            const QColor textColor = !enabled ? QColor(spec.colors.textDisabled)
                                              : selected ? QColor(active ? spec.editor.selectionFg
                                                                         : spec.colors.textSelected)
                                                         : QColor(spec.colors.textPrimary);
            painter->setPen(textColor);
            const QString elided = QFontMetrics(opt.font).elidedText(text, Qt::ElideRight, textRect.width());
            painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
            painter->restore();
        }
        const QColor chevronColor = !enabled ? QColor(spec.colors.textDisabled)
                                             : (selected && active) ? QColor(spec.editor.selectionFg)
                                                                    : QColor(spec.isDark ? spec.colors.textMuted
                                                                                         : spec.colors.textSecondary);
        quesail::ui::drawChevron(*painter, chevronRect, chevronColor, Qt::DownArrow, 3.2, 1.6);
    }

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &,
                          const QModelIndex &index) const override {
        const bool rel = isRelationalLoaded_ && isRelationalLoaded_();
        if (!isComboColumn(index.column()))
            return new quesail::ui::TextInput(parent);

        auto *combo = new quesail::ui::Select(parent);
        if (!rel && index.column() == 1) {
            combo->setEditable(true);
            for (const char *t : {"keyword", "text", "long", "double", "boolean", "date", "geo_point", "ip", "array"})
                combo->addItem(QString::fromLatin1(t));
            return combo;
        }
        if (rel && index.column() == 2) {
            const auto keys = quesail::generationRuleKeys();
            const auto labels = quesail::generationRuleLabels();
            for (int i = 0; i < keys.size() && i < labels.size(); ++i)
                combo->addItem(quesail::trText(labels.at(i)), keys.at(i));
        } else if (!rel && index.column() == 2) {
            const auto keys = quesail::documentGenerationRuleKeys();
            const auto labels = quesail::documentGenerationRuleLabels();
            for (int i = 0; i < keys.size() && i < labels.size(); ++i)
                combo->addItem(quesail::trText(labels.at(i)), keys.at(i));
        } else if (rel && index.column() == 4) {
            combo->addItem(quesail::trText(QStringLiteral("均匀")), QStringLiteral("均匀"));
            combo->addItem(quesail::trText(QStringLiteral("偏低")), QStringLiteral("偏低"));
            combo->addItem(quesail::trText(QStringLiteral("偏高")), QStringLiteral("偏高"));
            combo->addItem(quesail::trText(QStringLiteral("钟形")), QStringLiteral("钟形"));
        }
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, combo](int) {
            auto *self = const_cast<DataGeneratorFieldDelegate *>(this);
            emit self->commitData(combo);
            emit self->closeEditor(combo);
        });
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        if (auto *combo = qobject_cast<QComboBox *>(editor)) {
            const bool rel = isRelationalLoaded_ && isRelationalLoaded_();
            if (!rel && index.column() == 1) {
                combo->setEditText(index.data(Qt::DisplayRole).toString());
                return;
            }
            const QString key = index.data(Qt::UserRole).toString().trimmed();
            int idx = key.isEmpty() ? -1 : combo->findData(key);
            if (idx < 0)
                idx = combo->findText(index.data(Qt::DisplayRole).toString());
            if (idx >= 0)
                combo->setCurrentIndex(idx);
            return;
        }
        QStyledItemDelegate::setEditorData(editor, index);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model,
                      const QModelIndex &index) const override {
        if (auto *combo = qobject_cast<QComboBox *>(editor)) {
            const bool rel = isRelationalLoaded_ && isRelationalLoaded_();
            if (!rel && index.column() == 1) {
                const QString text = combo->currentText().trimmed();
                model->setData(index, text, Qt::DisplayRole);
                model->setData(index, text, Qt::UserRole);
                return;
            }
            const QVariant key = combo->currentData();
            model->setData(index, combo->currentText(), Qt::DisplayRole);
            model->setData(index, key.isValid() ? key : combo->currentText(), Qt::UserRole);
            return;
        }
        QStyledItemDelegate::setModelData(editor, model, index);
    }

private:
    bool isComboColumn(int col) const {
        const bool rel = isRelationalLoaded_ && isRelationalLoaded_();
        return rel ? (col == 2 || col == 4) : (col == 1 || col == 2);
    }

    std::function<bool()> isRelationalLoaded_;
};

using quesail::ui::collectRelationalTablesInScope;
using quesail::ui::buildSyntheticRelationalTable;
using quesail::ui::documentsToQueryResult;
using quesail::ui::formatGenerationPreviewSql;

QString multiTableNodeKey(const quesail::CatalogNode &node) {
    return node.schema.trimmed() + QLatin1Char('.') + node.object.trimmed();
}

QString targetKindKey(quesail::DataGenerationTargetKind kind) {
    if (kind == quesail::DataGenerationTargetKind::Elasticsearch)
        return QStringLiteral("elasticsearch");
    if (kind == quesail::DataGenerationTargetKind::MongoDb)
        return QStringLiteral("mongodb");
    return QStringLiteral("relational");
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

    // 1. Target selector & preset bar card
    topCard_ = new QFrame(this);
    styleToolbarStrip(topCard_);
    auto *topCardLayout = new QVBoxLayout(topCard_);
    topCardLayout->setContentsMargins(12, 10, 12, 10);
    topCardLayout->setSpacing(6);

    auto *topLayout = new QHBoxLayout;
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(8);

    auto *connLbl = new QLabel(trText(QStringLiteral("连接")), topCard_);
    connectionSelect_ = new Select(topCard_);
    connectionSelect_->setObjectName(QStringLiteral("dgConnectionSelect"));
    connectionSelect_->setMinimumWidth(180);
    connectionSelect_->setSearchMode(Select::SearchMode::Always);

    engineBadge_ = makeBadgeLabel(trText(QStringLiteral("多引擎数据生成")), QStringLiteral("info"), topCard_);
    engineBadge_->setObjectName(QStringLiteral("dgEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);

    scopeLabel_ = new QLabel(trText(QStringLiteral("数据库")), topCard_);
    scopeSelect_ = new Select(topCard_);
    scopeSelect_->setObjectName(QStringLiteral("dgScopeSelect"));
    scopeSelect_->setMinimumWidth(140);
    scopeSelect_->setSearchMode(Select::SearchMode::Always);

    schemaLabel_ = new QLabel(trText(QStringLiteral("Schema")), topCard_);
    schemaSelect_ = new Select(topCard_);
    schemaSelect_->setObjectName(QStringLiteral("dgSchemaSelect"));
    schemaSelect_->setMinimumWidth(130);
    schemaSelect_->setSearchMode(Select::SearchMode::Always);
    schemaLabel_->setVisible(false);
    schemaSelect_->setVisible(false);

    objectLabel_ = new QLabel(trText(QStringLiteral("目标对象")), topCard_);
    objectLabel_->setProperty("i18nSkip", true);
    objectSelect_ = new Select(topCard_);
    objectSelect_->setObjectName(QStringLiteral("dgObjectSelect"));
    objectSelect_->setSearchMode(Select::SearchMode::Always);
    objectSelect_->setEditable(true);
    objectSelect_->setInsertPolicy(QComboBox::NoInsert);
    if (auto *completer = objectSelect_->completer())
        completer->setCaseSensitivity(Qt::CaseSensitive);
    objectSelect_->setMinimumWidth(190);
    if (auto *edit = objectSelect_->lineEdit()) {
        edit->setPlaceholderText(trText(QStringLiteral("可留空或直接输入名称")));
        edit->setClearButtonEnabled(true);
    }

    topLayout->addWidget(connLbl);
    topLayout->addWidget(connectionSelect_, 2);
    topLayout->addWidget(engineBadge_);
    topLayout->addWidget(scopeLabel_);
    topLayout->addWidget(scopeSelect_, 1);
    topLayout->addWidget(schemaLabel_);
    topLayout->addWidget(schemaSelect_, 1);
    topLayout->addWidget(objectLabel_);
    topLayout->addWidget(objectSelect_, 2);
    topCardLayout->addLayout(topLayout);

    auto *presetBar = new QHBoxLayout;
    compactToolbarRow(presetBar, 0, 0, 0);
    presetBar->setSpacing(6);
    auto *presetLbl = new QLabel(trText(QStringLiteral("配置方案")), topCard_);
    presetSelect_ = new Select(topCard_);
    presetSelect_->setObjectName(QStringLiteral("dgPresetSelect"));
    presetSelect_->setMinimumWidth(200);
    presetSelect_->setSearchMode(Select::SearchMode::Always);
    savePresetBtn_ = new Button(QStringLiteral("保存方案"), QStringLiteral("dgSavePresetBtn"), QuickActionIcon::Save, topCard_);
    loadPresetBtn_ = new Button(QStringLiteral("加载方案"), QStringLiteral("dgLoadPresetBtn"), QuickActionIcon::Open, topCard_);
    deletePresetBtn_ = new Button(QStringLiteral("删除方案"), QStringLiteral("dgDeletePresetBtn"), QuickActionIcon::Remove, topCard_);
    presetBar->addWidget(presetLbl);
    presetBar->addWidget(presetSelect_);
    presetBar->addWidget(savePresetBtn_);
    presetBar->addWidget(loadPresetBtn_);
    presetBar->addWidget(deletePresetBtn_);
    presetBar->addStretch(1);
    topCardLayout->addLayout(presetBar);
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
    relGrid->setHorizontalSpacing(10);
    relGrid->setVerticalSpacing(6);
    relGenMode_ = new Select(relPage);
    relGenMode_->setObjectName(QStringLiteral("dgRelGenMode"));
    relGenMode_->addItem(trText(QStringLiteral("单表生成")), QStringLiteral("single"));
    relGenMode_->addItem(trText(QStringLiteral("多表关联批量生成（外键拓扑排序）")), QStringLiteral("multi"));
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
    relGrid->addWidget(new QLabel(trText(QStringLiteral("生成模式")), relPage), 0, 0);
    relGrid->addWidget(relGenMode_, 0, 1);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("生成规模")), relPage), 0, 2);
    relGrid->addWidget(relSizeMode_, 0, 3);
    relGrid->addWidget(relSizeInput_, 0, 4);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("随机种子")), relPage), 0, 5);
    relGrid->addWidget(relSeedInput_, 0, 6);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("输出方式")), relPage), 0, 7);
    relGrid->addWidget(relOutputMode_, 0, 8);
    relGrid->setColumnStretch(1, 1);
    relGrid->setColumnStretch(4, 1);
    relGrid->setColumnStretch(8, 1);

    relConflictPolicy_ = new Select(relPage);
    relConflictPolicy_->setObjectName(QStringLiteral("dgRelConflictPolicy"));
    relConflictPolicy_->addItem(trText(QStringLiteral("自动重生成并重试")), QStringLiteral("retry"));
    relConflictPolicy_->addItem(trText(QStringLiteral("跳过冲突行继续")), QStringLiteral("skip"));
    relConflictPolicy_->addItem(trText(QStringLiteral("遇错回滚中止（严格）")), QStringLiteral("abort"));
    relCommitMode_ = new Select(relPage);
    relCommitMode_->setObjectName(QStringLiteral("dgRelCommitMode"));
    relCommitMode_->addItem(trText(QStringLiteral("每 1000 行分批提交")), QStringLiteral("batch_1000"));
    relCommitMode_->addItem(trText(QStringLiteral("整批单事务提交")), QStringLiteral("single_tx"));
    relGrid->addWidget(new QLabel(trText(QStringLiteral("唯一冲突")), relPage), 1, 0);
    relGrid->addWidget(relConflictPolicy_, 1, 1);
    relGrid->addWidget(new QLabel(trText(QStringLiteral("提交方式")), relPage), 1, 2);
    relGrid->addWidget(relCommitMode_, 1, 3, 1, 2);
    turboBar_ = new DataGeneratorTurboBar(relPage);
    turboBar_->setExportLoaderHandler([this] { const auto prof = resolveSelectedProfile(false); if (!prof || !relTableLoaded_ || !relTableDef_) { quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("请先读取目标表结构")), trText(QStringLiteral("导出高速装载包前，请先选择连接与目标表并读取结构。"))); return; } DataGeneratorTurboBar::showExportLoaderBundleDialog(this, *prof, *relTableDef_, quesail::ui::collectRelationalRulesFromTable(fieldsTable_), buildRelationalTask(false).generation); });
    relGrid->addWidget(turboBar_, 2, 0, 1, 9);

    relMultiTablePanel_ = new QWidget(relPage);
    relMultiTablePanel_->setObjectName(QStringLiteral("dgRelMultiTablePanel"));
    auto *multiLayout = new QVBoxLayout(relMultiTablePanel_);
    multiLayout->setContentsMargins(0, 4, 0, 0);
    multiLayout->setSpacing(4);
    auto *multiBar = new QHBoxLayout;
    compactToolbarRow(multiBar, 0, 0, 0);
    multiBar->setSpacing(6);
    auto *multiTitle = new QLabel(trText(QStringLiteral("批量表选择与行数配置")), relMultiTablePanel_);
    multiSelectAllBtn_ = new Button(QStringLiteral("全选"), QStringLiteral("dgMultiSelectAllBtn"), QuickActionIcon::SelectAll, relMultiTablePanel_);
    multiSelectNoneBtn_ = new Button(QStringLiteral("全不选"), QStringLiteral("dgMultiSelectNoneBtn"), QuickActionIcon::Disable, relMultiTablePanel_);
    multiSelectRelatedBtn_ = new Button(QStringLiteral("仅选关联表"), QStringLiteral("dgMultiSelectRelatedBtn"), QuickActionIcon::Link, relMultiTablePanel_);
    multiApplyRowsBtn_ = new Button(QStringLiteral("同步默认行数"), QStringLiteral("dgMultiApplyRowsBtn"), QuickActionIcon::Check, relMultiTablePanel_);
    sortByFkBtn_ = new Button(QStringLiteral("按外键排序"), QStringLiteral("dgSortByFkBtn"), QuickActionIcon::Sequence, relMultiTablePanel_);
    multiBar->addWidget(multiTitle); multiBar->addStretch(1);
    multiBar->addWidget(multiSelectAllBtn_); multiBar->addWidget(multiSelectNoneBtn_); multiBar->addWidget(multiSelectRelatedBtn_);
    multiBar->addWidget(multiApplyRowsBtn_); multiBar->addWidget(sortByFkBtn_);
    multiLayout->addLayout(multiBar);

    relMultiTableList_ = new QTableWidget(relMultiTablePanel_);
    relMultiTableList_->setObjectName(QStringLiteral("dgRelMultiTableList"));
    relMultiTableList_->setColumnCount(5);
    relMultiTableList_->setHorizontalHeaderLabels({
        trText(QStringLiteral("目标表")),
        trText(QStringLiteral("生成行数")),
        trText(QStringLiteral("执行顺序")),
        trText(QStringLiteral("外键依赖")),
        trText(QStringLiteral("规则配置"))
    });
    relMultiTableList_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    relMultiTableList_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    relMultiTableList_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    relMultiTableList_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    relMultiTableList_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    relMultiTableList_->verticalHeader()->hide();
    relMultiTableList_->verticalHeader()->setDefaultSectionSize(26);
    relMultiTableList_->setSelectionBehavior(QAbstractItemView::SelectRows);
    relMultiTableList_->setSelectionMode(QAbstractItemView::SingleSelection);
    relMultiTableList_->setMinimumHeight(110);
    relMultiTableList_->setMaximumHeight(180);
    multiLayout->addWidget(relMultiTableList_);

    relMultiOrderHint_ = new QLabel(trText(QStringLiteral("提示：选中任意表行即可在下方配置该表字段规则；可点击“按外键排序”自动解析父子表顺序。")), relMultiTablePanel_);
    relMultiOrderHint_->setObjectName(QStringLiteral("dgRelMultiOrderHint"));
    relMultiOrderHint_->setProperty("i18nSkip", true);
    relMultiOrderHint_->setTextFormat(Qt::PlainText);
    relMultiOrderHint_->setWordWrap(true);
    relMultiOrderHint_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    multiLayout->addWidget(relMultiOrderHint_);

    relMultiTablePanel_->setVisible(false);
    relGrid->addWidget(relMultiTablePanel_, 3, 0, 1, 9);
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
    styleFlatPanel(rulesCard_);
    auto *rulesLayout = new QVBoxLayout(rulesCard_);
    rulesLayout->setContentsMargins(10, 8, 10, 8);
    rulesLayout->setSpacing(6);
    auto *rulesToolbar = new QHBoxLayout;
    compactToolbarRow(rulesToolbar, 0, 0, 0);
    fieldsTitleLabel_ = new QLabel(trText(QStringLiteral("字段生成规则")), rulesCard_);
    fieldsTitleLabel_->setObjectName(QStringLiteral("sectionTitle"));
    fieldsTitleLabel_->setProperty("i18nSkip", true);
    addFieldBtn_ = new Button(QStringLiteral("添加字段"), QStringLiteral("dgAddFieldBtn"), QuickActionIcon::Add, rulesCard_);
    removeFieldBtn_ = new Button(QStringLiteral("移除字段"), QStringLiteral("dgRemoveFieldBtn"), QuickActionIcon::Remove, rulesCard_);
    resetFieldsBtn_ = new Button(QStringLiteral("默认字段"), QStringLiteral("dgResetFieldsBtn"), QuickActionIcon::Refresh, rulesCard_);
    importConfigBtn_ = new Button(QStringLiteral("导入配置"), QStringLiteral("dgImportConfigBtn"), QuickActionIcon::Import, rulesCard_);
    exportConfigBtn_ = new Button(QStringLiteral("导出配置"), QStringLiteral("dgExportConfigBtn"), QuickActionIcon::Export, rulesCard_);
    rulesToolbar->addWidget(fieldsTitleLabel_);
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
    fieldsTable_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                                  QAbstractItemView::AnyKeyPressed);
    fieldsTable_->setItemDelegate(new DataGeneratorFieldDelegate(fieldsTable_, [this] { return relTableLoaded_; }));
    fieldsTable_->verticalHeader()->hide();
    fieldsTable_->verticalHeader()->setDefaultSectionSize(28);
    rulesLayout->addWidget(fieldsTable_, 1);
    splitter->addWidget(rulesCard_);

    previewRefreshTimer_ = new QTimer(this);
    previewRefreshTimer_->setSingleShot(true);
    previewRefreshTimer_->setInterval(80);
    connect(previewRefreshTimer_, &QTimer::timeout, this, &DataGeneratorPane::refreshLocalPreviewSnippet);

    previewCard_ = new QFrame(splitter);
    styleFlatPanel(previewCard_);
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
    statusLabel_ = new SingleLineStatusLabel(trText(QStringLiteral("就绪：可先生成预览，或选择目标后直接写入。")), this);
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

    connect(connectionSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &DataGeneratorPane::onConnectionChanged);
    connect(&quesail::ui::ScopeCatalogService::instance(), &quesail::ui::ScopeCatalogService::profileAuthenticated,
            this, [this](const QString &pid) {
                if (!pid.isEmpty() && pid == currentProfileId() && !running_ &&
                    ((scopeSelect_ && scopeSelect_->count() == 0) || (objectSelect_ && objectSelect_->count() == 0)))
                    loadScopesAsync(scopeSelect_ ? scopeSelect_->currentText().trimmed() : QString{});
            });
    connect(scopeSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &DataGeneratorPane::onScopeChanged);
    connect(schemaSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &DataGeneratorPane::onSchemaFilterChanged);
    connect(objectSelect_, &QComboBox::currentTextChanged, this, &DataGeneratorPane::onTargetObjectChanged);
    connect(objectSelect_, qOverload<int>(&QComboBox::activated),
            this, &DataGeneratorPane::onTargetObjectSelected);
    connect(objectSelect_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &DataGeneratorPane::onTargetObjectSelected);
    if (auto *edit = objectSelect_->lineEdit())
        connect(edit, &QLineEdit::editingFinished, this, [this] {
            if (running_ || isMultiTableMode() || applyingPreset_ || !objectSelect_) return;
            const QString objText = objectSelect_->currentText().trimmed();
            if (objText.isEmpty()) return;
            const QString key = currentProfileId() + QLatin1Char('\n') + (scopeSelect_ ? scopeSelect_->currentText() : QString()) + QLatin1Char('\n') + objText;
            if ((loadingSchema_ || relTableLoaded_) && activeSchemaRequestKey_ == key) return;
            loadTargetSchemaAsync(false);
        });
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
    connect(fieldsTable_, &QTableWidget::clicked, this, [this](const QModelIndex &index) {
        if (!index.isValid() || running_)
            return;
        const int col = index.column();
        const bool comboCol = relTableLoaded_ ? (col == 2 || col == 4) : (col == 1 || col == 2);
        if (!comboCol || !(index.flags() & Qt::ItemIsEditable))
            return;
        if (!fieldsTable_->viewport()->findChild<QComboBox *>())
            fieldsTable_->edit(index);
        QTimer::singleShot(0, fieldsTable_, [table = fieldsTable_, index] {
            if (!table || table->currentIndex() != index)
                return;
            if (auto *combo = table->viewport()->findChild<QComboBox *>())
                combo->showPopup();
        });
    });
    connect(fieldsTable_, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (loadingSchema_) return;
        if (col == 2 && row >= 0) {
            const QString ruleKey = itemKeyOrText(fieldsTable_->item(row, 2));
            if (auto *paramItem = fieldsTable_->item(row, 3)) {
                if (relTableLoaded_) {
                    if (relTableDef_ && row < relTableDef_->columns.size() && paramItem->text().trimmed().isEmpty()) {
                        const QSignalBlocker blocker(fieldsTable_);
                        paramItem->setText(quesail::generationRuleExample(ruleKey, relTableDef_->columns.at(row)));
                    }
                } else {
                    const QString fieldType = itemKeyOrText(fieldsTable_->item(row, 1));
                    const QString ex = quesail::documentGenerationRuleExample(ruleKey, fieldType);
                    if (!ex.isEmpty()) { const QSignalBlocker blocker(fieldsTable_); paramItem->setText(ex); }
                }
            }
        }
        if (relTableLoaded_ && relTableDef_) { const QSignalBlocker b(fieldsTable_); quesail::ui::decorateRelationalRuleRows(fieldsTable_, *relTableDef_, currentDriver()); if (isMultiTableMode() && !switchingMultiTableRow_) saveActiveMultiTableRules(); }
        scheduleLocalPreviewRefresh();
    });
    quesail::ui::attachRuleTableContextMenu(fieldsTable_, [this] { return relTableLoaded_ && relTableDef_.has_value(); }, [this](int row) {
        if (!relTableLoaded_ || !relTableDef_ || row < 0 || row >= relTableDef_->columns.size()) return;
        const auto &col = relTableDef_->columns.at(row); const auto obj = quesail::suggestedGenerationRules(*relTableDef_, currentDriver()).value(col.name).toObject();
        const QString kind = obj.value(QLatin1String("kind")).toString(QStringLiteral("default")); const QString val = obj.value(QLatin1String("value")).toString(); const QString dist = obj.value(QLatin1String("distribution")).toString(QStringLiteral("均匀"));
        { const QSignalBlocker b(fieldsTable_); if (auto *it = fieldsTable_->item(row, 2)) { it->setText(relRuleLabelForKey(kind)); it->setData(Qt::UserRole, kind); } if (auto *it = fieldsTable_->item(row, 3)) it->setText(val); if (auto *it = fieldsTable_->item(row, 4)) { it->setText(distLabelForKey(dist)); it->setData(Qt::UserRole, dist); } quesail::ui::decorateRelationalRuleRows(fieldsTable_, *relTableDef_, currentDriver()); }
        if (isMultiTableMode()) saveActiveMultiTableRules();
        scheduleLocalPreviewRefresh();
    }, [this] { if (relTableLoaded_ && relTableDef_) { if (isMultiTableMode()) { multiTableRuleOverrides_.remove(editingMultiTableKey_); } populateRelationalTableFields(*relTableDef_); if (isMultiTableMode()) { for (int r = 0; r < relMultiTableList_->rowCount(); ++r) if (auto *it = relMultiTableList_->item(r, 0); it && multiTableNodeKey(it->data(Qt::UserRole).value<quesail::CatalogNode>()) == editingMultiTableKey_) if (auto *st = relMultiTableList_->item(r, 4)) st->setText(trText(QStringLiteral("默认"))); } scheduleLocalPreviewRefresh(); } });
    for (auto *combo : {relSizeMode_, relOutputMode_, esIdStrategy_, esRefreshPolicy_, esOutputMode_, mongoIdStrategy_, mongoOutputMode_}) {
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { updateActionStates(); refreshLocalPreviewSnippet(); });
    }
    for (auto *input : {esIdPrefix_, esRoutingField_, mongoIdPrefix_, esCountInput_, mongoCountInput_, relSizeInput_}) {
        connect(input, &QLineEdit::textChanged, this, [this] { refreshLocalPreviewSnippet(); });
    }
    connect(mongoOrderedCheck_, &QCheckBox::toggled, this, [this] { refreshLocalPreviewSnippet(); });
    connect(presetSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { updateActionStates(); });
    connect(savePresetBtn_, &QToolButton::clicked, this, &DataGeneratorPane::saveCurrentPreset);
    connect(loadPresetBtn_, &QToolButton::clicked, this, &DataGeneratorPane::loadSelectedPreset);
    connect(deletePresetBtn_, &QToolButton::clicked, this, &DataGeneratorPane::deleteSelectedPreset);
    connect(relGenMode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateRelationalModeUi();
        updateActionStates();
    });
    connect(relSizeInput_, &QLineEdit::textChanged, this, [this] {
        if (isMultiTableMode())
            applyDefaultRowCountToMultiTables(true);
    });
    connect(multiSelectAllBtn_, &QToolButton::clicked, this, [this] {
        multiTableSelectionTouched_ = true; const QSignalBlocker blocker(relMultiTableList_);
        for (int r = 0; r < relMultiTableList_->rowCount(); ++r) if (auto *item = relMultiTableList_->item(r, 0)) item->setCheckState(Qt::Checked);
        if (!relCachedTableDefs_.isEmpty()) refreshMultiTableDependencyHint();
        updateActionStates();
    });
    connect(multiSelectNoneBtn_, &QToolButton::clicked, this, [this] {
        multiTableSelectionTouched_ = true; const QSignalBlocker blocker(relMultiTableList_);
        for (int r = 0; r < relMultiTableList_->rowCount(); ++r) if (auto *item = relMultiTableList_->item(r, 0)) item->setCheckState(Qt::Unchecked);
        if (!relCachedTableDefs_.isEmpty()) refreshMultiTableDependencyHint();
        updateActionStates();
    });
    connect(multiSelectRelatedBtn_, &QToolButton::clicked, this, [this] {
        multiTableSelectionTouched_ = false;
        if (relCachedTableDefs_.isEmpty()) { sortMultiTablesByForeignKeysAsync(true); return; }
        QVector<quesail::TableDefinition> defs; defs.reserve(relCachedTableDefs_.size()); for (const auto &d : relCachedTableDefs_) defs.append(d);
        const auto fkRel = quesail::ui::analyzeMultiTableFkRelations(defs, quesail::isCaseSensitiveTableIdentifierDriver(currentDriver()));
        { const QSignalBlocker blocker(relMultiTableList_); for (int r = 0; r < relMultiTableList_->rowCount(); ++r) if (auto *item = relMultiTableList_->item(r, 0)) item->setCheckState(fkRel.relatedKeys.contains(multiTableNodeKey(item->data(Qt::UserRole).value<quesail::CatalogNode>())) ? Qt::Checked : Qt::Unchecked); }
        refreshMultiTableDependencyHint(); updateActionStates();
    });
    connect(multiApplyRowsBtn_, &QToolButton::clicked, this, [this] {
        applyDefaultRowCountToMultiTables(false);
    });
    connect(sortByFkBtn_, &QToolButton::clicked, this, [this] { sortMultiTablesByForeignKeysAsync(true); });
    connect(relMultiTableList_, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { onMultiTableRowSelectionChanged(); });
    connect(relMultiTableList_, &QTableWidget::itemSelectionChanged, this, [this] { onMultiTableRowSelectionChanged(); });
    connect(relMultiTableList_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (!item) return;
        if (item->column() == 0 && !relCachedTableDefs_.isEmpty()) {
            multiTableSelectionTouched_ = true;
            refreshMultiTableDependencyHint();
        } else if (item->column() == 0) {
            multiTableSelectionTouched_ = true;
        } else if (item->column() == 1) {
            bool ok = false;
            const qint64 n = item->text().trimmed().toLongLong(&ok);
            const qint64 clamped = ok && n > 0 ? qBound<qint64>(1, n, quesail::maximumGenerationRows) : defaultMultiTableRowCount();
            const QSignalBlocker blocker(relMultiTableList_);
            item->setText(QString::number(clamped));
            item->setData(Qt::UserRole + 1, true);
        }
        updateActionStates();
    });
    refreshPresetList();
}

void DataGeneratorPane::applyThemeStyles() {
    if (previewEditor_) previewEditor_->refreshTheme();
    if (turboBar_) turboBar_->applyThemeStyles();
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

void DataGeneratorPane::setOpenObjectDefinitionHandler(OpenObjectDefinitionFn handler) {
    openObjectDefinition_ = std::move(handler);
}

void DataGeneratorPane::showGenerationErrorDialog(const QString &title,
                                                  const QString &errorText,
                                                  const QString &targetProfileId,
                                                  const quesail::CatalogNode &targetNode,
                                                  const std::optional<quesail::TableDefinition> &tableDef) {
    quesail::ui::MessageDialog dialog(QMessageBox::Warning, title, errorText, QMessageBox::Ok, this);
    QPushButton *openRefBtn = nullptr;
    QPushButton *openTableBtn = nullptr;
    quesail::CatalogNode refNode;

    if (openObjectDefinition_ && !targetProfileId.isEmpty()) {
        const auto ref = quesail::extractErrorObjectReference(errorText);
        if (ref.valid()) {
            refNode.database = targetNode.database;
            refNode.schema = ref.schema.isEmpty() ? targetNode.schema : ref.schema;
            refNode.object = ref.object;
            refNode.name = ref.object;
            refNode.kind = ref.kindHint;
            if (tableDef) {
                const quesail::TableObject *matchedTrigger = nullptr;
                for (const auto &obj : tableDef->objects) {
                    if (obj.kind != quesail::TableObjectKind::Trigger)
                        continue;
                    if (obj.name == ref.object) {
                        matchedTrigger = &obj;
                        break;
                    }
                    if (!matchedTrigger && obj.name.compare(ref.object, Qt::CaseInsensitive) == 0)
                        matchedTrigger = &obj;
                }
                if (matchedTrigger) {
                    refNode.kind = QStringLiteral("trigger");
                    refNode.object = matchedTrigger->name;
                    refNode.name = matchedTrigger->name;
                    refNode.key = targetNode.object;
                }
            }
            if (refNode.kind == QLatin1String("trigger") && refNode.key.isEmpty() && !targetNode.object.isEmpty())
                refNode.key = targetNode.object;
            if (refNode.kind.isEmpty() && !targetNode.object.isEmpty() &&
                refNode.object.compare(targetNode.object, Qt::CaseInsensitive) == 0) {
                refNode.kind = targetNode.kind;
            }
            openRefBtn = dialog.addButton(
                quesail::trText(QStringLiteral("查看对象定义：%1")).arg(ref.displayName()),
                QMessageBox::ActionRole);
            openRefBtn->setObjectName(QStringLiteral("dgOpenErrorObjectBtn"));
        }
        if (!targetNode.object.isEmpty() && targetNode.kind == QLatin1String("table") &&
            (!ref.valid() || ref.object.compare(targetNode.object, Qt::CaseInsensitive) != 0)) {
            openTableBtn = dialog.addButton(
                quesail::trText(QStringLiteral("打开表设计：%1")).arg(targetNode.object),
                QMessageBox::ActionRole);
            openTableBtn->setObjectName(QStringLiteral("dgOpenErrorTableBtn"));
        }
    }

    dialog.setDefaultButton(QMessageBox::Ok);
    dialog.exec();
    if (openRefBtn && dialog.clickedButton() == openRefBtn) {
        openObjectDefinition_(targetProfileId, refNode, targetNode);
    } else if (openTableBtn && dialog.clickedButton() == openTableBtn) {
        openObjectDefinition_(targetProfileId, targetNode, targetNode);
    }
}

void DataGeneratorPane::configureTarget(const QString &profileId, const quesail::CatalogNode &node, bool authenticateIfNeeded) {
    refreshConnections();
    if (!profileId.isEmpty()) {
        const int idx = connectionSelect_->findData(profileId);
        if (idx >= 0) {
            const QSignalBlocker blocker(connectionSelect_);
            connectionSelect_->setCurrentIndex(idx);
        }
    }
    const auto drv = currentDriver();
    const bool schemaOnly = quesail::ui::driverIsSchemaOnlyScope(drv);
    const bool twoLevel = quesail::ui::driverHasDatabaseAndSchema(drv);
    if (schemaOnly) { pendingDesiredScope_ = !node.schema.isEmpty() ? node.schema : node.database; pendingDesiredSchema_.clear(); }
    else if (twoLevel) { pendingDesiredScope_ = node.database; pendingDesiredSchema_ = node.schema; }
    else { pendingDesiredScope_ = !node.database.isEmpty() ? node.database : node.schema; pendingDesiredSchema_.clear(); }
    activeNode_ = node;
    pendingDesiredObject_ = node.object;
    if (relGenMode_) {
        const QSignalBlocker modeBlocker(relGenMode_);
        const bool wantMulti = node.object.isEmpty() && (node.kind == QLatin1String("tables") || node.kind == QLatin1String("schema") || node.kind == QLatin1String("database"));
        if (const int mIdx = relGenMode_->findData(wantMulti ? QStringLiteral("multi") : QStringLiteral("single")); mIdx >= 0 && (!node.object.isEmpty() || wantMulti)) relGenMode_->setCurrentIndex(mIdx);
    }
    if (authenticateIfNeeded && !currentProfileId().isEmpty()) (void)resolveSelectedProfile(true);
    const QString preDb = pendingDesiredScope_, preSch = pendingDesiredSchema_;
    onConnectionChanged();
    if (!preDb.isEmpty() && scopeSelect_) { quesail::CatalogNode sn; sn.kind = schemaOnly ? QStringLiteral("schema") : QStringLiteral("database"); if (schemaOnly) sn.schema = preDb; else sn.database = preDb; sn.name = preDb; quesail::ui::populateScopeSelectWithFallback(scopeSelect_, {sn}, preDb, schemaOnly, generatorScopeLabel); }
    if (twoLevel && !preSch.isEmpty() && schemaSelect_) { quesail::CatalogNode dn; dn.kind = QStringLiteral("database"); dn.database = preDb; dn.name = preDb; quesail::CatalogNode shn; shn.kind = QStringLiteral("schema"); shn.database = preDb; shn.schema = preSch; shn.name = preSch; quesail::ui::populateSchemaSelectWithFallback(schemaSelect_, {shn}, dn, preSch); }
    emitTabTitle();
    if (!node.object.isEmpty()) {
        const QSignalBlocker objBlocker(objectSelect_);
        objectSelect_->addItem(node.object, QVariant::fromValue(node));
        objectSelect_->setCurrentIndex(0);
        loadTargetSchemaAsync(authenticateIfNeeded);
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
    ++schemaListRequestSeq_;
    ++objectRequestSeq_;
    ++schemaRequestSeq_;
    ++multiTableRequestSeq_;
    loadingSchema_ = false;
    sortingMultiTables_ = false;
    activeSchemaRequestKey_.clear();
    profileId = currentProfileId();
    relTableLoaded_ = false;
    relTableDef_.reset();
    relAvailableTables_.clear();
    relCachedTableDefs_.clear();
    multiTableRuleOverrides_.clear();
    editingMultiTableKey_.clear();
    multiTableSelectionTouched_ = false;
    lastMultiTableHasCycles_ = false;
    lastMultiTableCycleTables_.clear();
    fullGeneratedScript_.clear();
    if (schemaSelect_) { const QSignalBlocker sb(schemaSelect_); schemaSelect_->clear(); }
    if (!applyingPreset_) {
        pendingMultiTablePreset_ = QJsonArray{};
        if (presetSelect_) {
            const QSignalBlocker presetBlocker(presetSelect_);
            presetSelect_->setCurrentIndex(-1);
        }
        if (pendingDesiredObject_.isEmpty() && objectSelect_) {
            const QSignalBlocker objBlocker(objectSelect_);
            objectSelect_->clear();
            objectSelect_->setCurrentIndex(-1);
            objectSelect_->setEditText({});
        }
    }
    syncMultiTableListFromAvailable();
    updateEngineUi();
    populateDefaultStarterFields();
    refreshLocalPreviewSnippet();
    updateActionStates();
    const QString desiredScope = std::exchange(pendingDesiredScope_, {});
    if (!profileId.isEmpty())
        loadScopesAsync(desiredScope);
}

void DataGeneratorPane::updateEngineUi() {
    const auto driver = currentDriver();
    const auto targetKind = quesail::dataGenerationTargetKind(driver);
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        configStack_->setCurrentIndex(1);
        engineBadge_->setText(trText(QStringLiteral("Elasticsearch · 索引 Bulk 生成")));
        scopeLabel_->setVisible(false);
        scopeSelect_->setVisible(false);
        if (schemaLabel_) schemaLabel_->setVisible(false);
        if (schemaSelect_) schemaSelect_->setVisible(false);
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
        if (schemaLabel_) schemaLabel_->setVisible(false);
        if (schemaSelect_) schemaSelect_->setVisible(false);
        objectLabel_->setText(trText(QStringLiteral("目标集合")));
        if (auto *edit = objectSelect_->lineEdit())
            edit->setPlaceholderText(trText(QStringLiteral("选择或输入集合名称（留空可生成脚本）")));
        openTargetBtn_->setText(trText(QStringLiteral("在查询页打开")));
        previewEditor_->setDiagnosticContext(driver);
    } else {
        configStack_->setCurrentIndex(0);
        if (turboBar_) turboBar_->updateForDriver(driver);
        engineBadge_->setText(trText(QStringLiteral("关系型数据库 · 表数据生成")));
        const bool twoLevel = quesail::ui::driverHasDatabaseAndSchema(driver);
        const bool schemaOnly = quesail::ui::driverIsSchemaOnlyScope(driver);
        scopeLabel_->setVisible(true);
        scopeLabel_->setText(schemaOnly ? trText(QStringLiteral("Schema")) : trText(QStringLiteral("数据库")));
        scopeSelect_->setVisible(true);
        if (schemaLabel_) schemaLabel_->setVisible(twoLevel);
        if (schemaSelect_) schemaSelect_->setVisible(twoLevel);
        objectLabel_->setText(trText(QStringLiteral("目标表")));
        if (auto *edit = objectSelect_->lineEdit())
            edit->setPlaceholderText(trText(QStringLiteral("选择已有表，或留空生成 INSERT 脚本")));
        openTargetBtn_->setText(trText(QStringLiteral("在查询页打开")));
        previewEditor_->setDiagnosticContext(driver);
    }
    updateRelationalModeUi();
    emitTabTitle();
}

void DataGeneratorPane::onScopeChanged() {
    ++schemaListRequestSeq_; ++objectRequestSeq_; ++multiTableRequestSeq_;
    const auto drv = currentDriver();
    const auto dbSel = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    const auto schSel = (schemaSelect_ && schemaSelect_->isVisible()) ? schemaSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    if (!quesail::ui::generatorScopeMatchesActiveNode(activeNode_, dbSel, schSel, quesail::ui::driverHasDatabaseAndSchema(drv), quesail::ui::driverIsSchemaOnlyScope(drv))) {
        ++schemaRequestSeq_; loadingSchema_ = false; activeSchemaRequestKey_.clear();
    }
    sortingMultiTables_ = false; relAvailableTables_.clear(); relCachedTableDefs_.clear();
    multiTableRuleOverrides_.clear(); editingMultiTableKey_.clear(); multiTableSelectionTouched_ = false;
    lastMultiTableHasCycles_ = false; lastMultiTableCycleTables_.clear();
    syncMultiTableListFromAvailable(); emitTabTitle();
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Elasticsearch) return;
    if (currentTargetKind() == quesail::DataGenerationTargetKind::Relational && quesail::ui::driverHasDatabaseAndSchema(drv)) { loadSchemasAsync(std::exchange(pendingDesiredSchema_, {})); return; }
    loadObjectsAsync(std::exchange(pendingDesiredObject_, {}));
}

void DataGeneratorPane::onSchemaFilterChanged() {
    ++objectRequestSeq_; ++multiTableRequestSeq_;
    const auto drv = currentDriver();
    const auto dbSel = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    const auto schSel = (schemaSelect_ && schemaSelect_->isVisible()) ? schemaSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    if (!quesail::ui::generatorScopeMatchesActiveNode(activeNode_, dbSel, schSel, quesail::ui::driverHasDatabaseAndSchema(drv), quesail::ui::driverIsSchemaOnlyScope(drv))) {
        ++schemaRequestSeq_; loadingSchema_ = false; activeSchemaRequestKey_.clear();
    }
    sortingMultiTables_ = false; relAvailableTables_.clear(); relCachedTableDefs_.clear();
    editingMultiTableKey_.clear(); multiTableSelectionTouched_ = false;
    syncMultiTableListFromAvailable(); emitTabTitle();
    loadObjectsAsync(std::exchange(pendingDesiredObject_, {}));
}

void DataGeneratorPane::onTargetObjectChanged() {
    ++schemaRequestSeq_;
    loadingSchema_ = false;
    activeSchemaRequestKey_.clear();
    relTableLoaded_ = false;
    relTableDef_.reset();
    refreshLocalPreviewSnippet();
    updateActionStates();
}

void DataGeneratorPane::onTargetObjectSelected(int index) {
    if (index < 0 || running_ || isMultiTableMode() || applyingPreset_ || !objectSelect_)
        return;
    const QString objText = objectSelect_->itemText(index).trimmed();
    if (objText.isEmpty())
        return;
    const QString key = currentProfileId() + QLatin1Char('\n') +
                        (scopeSelect_ ? scopeSelect_->currentText() : QString()) + QLatin1Char('\n') + objText;
    if ((loadingSchema_ || relTableLoaded_) && activeSchemaRequestKey_ == key)
        return;
    loadTargetSchemaAsync(false);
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
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        Q_UNUSED(targetKind);
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, scopes, desiredScope, error, connSeq]() {
            if (!guard || guard->connectionRequestSeq_ != connSeq || guard->currentProfileId() != profileId) return;
            quesail::ui::populateScopeSelectWithFallback(guard->scopeSelect_, scopes, desiredScope, quesail::ui::driverIsSchemaOnlyScope(guard->currentDriver()), generatorScopeLabel);
            if (!error.isEmpty()) guard->statusLabel_->setError(quesail::trText(QStringLiteral("读取库列表失败：%1")).arg(error));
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

void DataGeneratorPane::loadSchemasAsync(const QString &desiredSchema) {
    const auto profOpt = resolveSelectedProfile(false);
    if (!profOpt) return;
    const auto profile = *profOpt;
    const quesail::CatalogNode dbNode = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 seq = ++schemaListRequestSeq_;
    auto *worker = QThread::create([guard, profile, dbNode, desiredSchema, token, seq]() {
        QVector<quesail::CatalogNode> schemas;
        try {
            const quesail::CatalogNode eff = dbNode.kind.isEmpty() ? quesail::CatalogNode{QStringLiteral("database"), profile.database, {}, {}, {}} : dbNode;
            const auto scoped = quesail::scopeDatabase(profile, eff);
            auto db = quesail::connectDatabase(scoped);
            const auto res = quesail::loadCatalog(*db, scoped, eff, token);
            for (const auto &n : res.nodes) if (n.kind == QLatin1String("schema") && !quesail::isSystemCatalogNode(profile.driver, n)) schemas << n;
        } catch (...) {}
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, schemas, dbNode, desiredSchema, seq]() {
            if (!guard || guard->schemaListRequestSeq_ != seq || guard->currentProfileId() != profileId || !guard->schemaSelect_) return;
            quesail::ui::populateSchemaSelectWithFallback(guard->schemaSelect_, schemas, dbNode, desiredSchema);
            guard->onSchemaFilterChanged();
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] { activeWorkers_.removeOne(worker); worker->deleteLater(); });
    worker->start();
}

void DataGeneratorPane::loadObjectsAsync(const QString &desiredObject) {
    const auto profOpt = resolveSelectedProfile(false);
    if (!profOpt) return;
    const auto profile = *profOpt;
    const auto targetKind = quesail::dataGenerationTargetKind(profile.driver);
    const quesail::CatalogNode dbScope = scopeSelect_->currentData().value<quesail::CatalogNode>();
    const quesail::CatalogNode schScope = (schemaSelect_ && schemaSelect_->isVisible()) ? schemaSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    const quesail::CatalogNode scopeNode = !schScope.schema.isEmpty() ? schScope : dbScope;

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
                objects = collectRelationalTablesInScope(*db, scoped, effectiveScope, token);
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, targetKind, objects, scopeNode, desiredObject, error, objSeq]() {
            if (!guard || guard->objectRequestSeq_ != objSeq || guard->currentProfileId() != profileId) return;
            const QString typed = guard->objectSelect_->currentText().trimmed();
            const QSignalBlocker blocker(guard->objectSelect_);
            guard->objectSelect_->clear();
            int exactMatchIdx = -1;
            int foldedMatchIdx = -1;
            const QString target = !desiredObject.isEmpty() ? desiredObject : typed;
            for (int i = 0; i < objects.size(); ++i) {
                const auto &o = objects.at(i);
                const QString label = relationalObjectLabel(o, scopeNode);
                guard->objectSelect_->addItem(label, QVariant::fromValue(o));
                if (!target.isEmpty()) {
                    if (exactMatchIdx < 0 && (o.object == target || label == target)) {
                        exactMatchIdx = i;
                    } else if (foldedMatchIdx < 0 &&
                               (o.object.compare(target, Qt::CaseInsensitive) == 0 ||
                                label.compare(target, Qt::CaseInsensitive) == 0)) {
                        foldedMatchIdx = i;
                    }
                }
            }
            const int matchIdx = exactMatchIdx >= 0 ? exactMatchIdx : foldedMatchIdx;
            if (matchIdx >= 0) {
                guard->objectSelect_->setCurrentIndex(matchIdx);
            } else if (!target.isEmpty()) {
                guard->objectSelect_->setEditText(target);
            } else {
                guard->objectSelect_->setCurrentIndex(-1);
                guard->objectSelect_->setEditText({});
            }
            if (targetKind == quesail::DataGenerationTargetKind::Relational)
                guard->relAvailableTables_ = objects;
            else
                guard->relAvailableTables_.clear();
            guard->syncMultiTableListFromAvailable();
            if (guard->isMultiTableMode() && !guard->running_ && !guard->sortingMultiTables_ &&
                guard->relMultiTableList_ && guard->relMultiTableList_->rowCount() > 0 &&
                guard->relCachedTableDefs_.isEmpty()) {
                guard->sortMultiTablesByForeignKeysAsync(false);
            } else if (matchIdx >= 0 && !guard->isMultiTableMode() && !guard->applyingPreset_ &&
                       !guard->relTableLoaded_ && !guard->loadingSchema_) {
                const QString objText = guard->objectSelect_->itemText(matchIdx).trimmed();
                const QString key = guard->currentProfileId() + QLatin1Char('\n') +
                                    (guard->scopeSelect_ ? guard->scopeSelect_->currentText() : QString()) +
                                    QLatin1Char('\n') + objText;
                if (guard->activeSchemaRequestKey_ != key)
                    guard->loadTargetSchemaAsync(false);
            }
            guard->updateActionStates();
            if (!error.isEmpty()) {
                guard->statusLabel_->setError(quesail::trText(QStringLiteral("读取对象列表失败：%1")).arg(error));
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

void DataGeneratorPane::loadTargetSchemaAsync(bool authenticateIfNeeded) {
    const QString objText = objectSelect_->currentText().trimmed();
    if (objText.isEmpty()) {
        statusLabel_->setWarning(quesail::trText(QStringLiteral("未指定目标对象，已使用默认示例字段规则。")));
        return;
    }
    const auto profOpt = resolveSelectedProfile(authenticateIfNeeded);
    if (!profOpt) {
        if (authenticateIfNeeded)
            statusLabel_->setWarning(quesail::trText(QStringLiteral("请先选择有效的数据库连接。")));
        return;
    }
    const auto profile = *profOpt;
    const auto targetKind = quesail::dataGenerationTargetKind(profile.driver);
    quesail::CatalogNode node = resolveSelectedObjectNode();
    if (node.database.isEmpty())
        node.database = profile.database;

    ++schemaRequestSeq_;
    const quint64 schemaSeq = schemaRequestSeq_;
    activeSchemaRequestKey_ = profile.id + QLatin1Char('\n') +
                              (scopeSelect_ ? scopeSelect_->currentText() : QString()) + QLatin1Char('\n') + objText;
    loadingSchema_ = true;
    statusLabel_->setStatus(quesail::trText(QStringLiteral("正在读取目标结构…")), quesail::ui::StatusTone::Normal);
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 connSeq = connectionRequestSeq_;
    auto *worker = QThread::create([guard, profile, targetKind, node, token, connSeq, schemaSeq]() {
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
                const auto res = db->execute(quesail::serializeMongoCommandJson(cmd, false), limits, token);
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
                const auto res = db->execute(quesail::serializeMongoCommandJson(cmd, false), limits, token);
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
                relDef = quesail::readTableDefinition(*db, scoped, node, token, true);
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }

        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, targetKind, node, relDef, docFields, error, connSeq, schemaSeq]() {
            if (!guard || guard->connectionRequestSeq_ != connSeq || guard->schemaRequestSeq_ != schemaSeq ||
                guard->currentProfileId() != profileId) return;
            guard->loadingSchema_ = false;
            guard->activeNode_ = node;
            if (!error.isEmpty()) {
                guard->statusLabel_->setError(quesail::trText(QStringLiteral("读取结构失败：%1")).arg(error));
                guard->updateActionStates();
                return;
            }
            if (targetKind == quesail::DataGenerationTargetKind::Relational && relDef) {
                guard->relTableLoaded_ = true;
                guard->relTableDef_ = relDef;
                guard->populateRelationalTableFields(*relDef);
                guard->updateFieldsHeaderTitle(&(*relDef));
                guard->emitTabTitle();
                const int trgCnt = quesail::ui::countEnabledTriggersOnTable(*relDef);
                const QString baseMsg = quesail::trText(QStringLiteral("已加载表 %1（%2 列）")).arg(node.object).arg(relDef->columns.size());
                if (trgCnt > 0) guard->statusLabel_->setWarning(baseMsg + quesail::trText(QStringLiteral(" · 含 %1 个启用触发器")).arg(trgCnt));
                else guard->statusLabel_->setSuccess(baseMsg);
            } else if (!docFields.isEmpty()) {
                guard->populateDocumentFields(docFields);
                guard->statusLabel_->setSuccess(quesail::trText(QStringLiteral("已从 %1 推断 %2 个字段规则")).arg(node.object).arg(docFields.size()));
            } else {
                guard->statusLabel_->setWarning(quesail::trText(QStringLiteral("目标暂未定义字段，可继续使用当前规则或手动添加字段。")));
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
        const auto drv = currentDriver();
        const QString textType = (drv == quesail::DatabaseKind::DuckDb)
            ? QStringLiteral("VARCHAR")
            : QStringLiteral("VARCHAR(120)");
        const QString shortTextType = (drv == quesail::DatabaseKind::DuckDb)
            ? QStringLiteral("VARCHAR")
            : QStringLiteral("VARCHAR(32)");
        const QString timestampType = (drv == quesail::DatabaseKind::SQLServer)
            ? QStringLiteral("DATETIME2")
            : QStringLiteral("TIMESTAMP");
        const QVector<quesail::DocumentFieldSpec> starter{
            {QStringLiteral("id"), QStringLiteral("BIGINT"), QStringLiteral("sequence"), QStringLiteral("1"), 0},
            {QStringLiteral("title"), textType, QStringLiteral("series"), QStringLiteral("row_"), 0},
            {QStringLiteral("status"), shortTextType, QStringLiteral("choice"), QStringLiteral("active@60;pending@25;closed@15"), 0},
            {QStringLiteral("amount"), QStringLiteral("DECIMAL(12,2)"), QStringLiteral("number"), QStringLiteral("10..999.99"), 0},
            {QStringLiteral("created_at"), timestampType, QStringLiteral("temporal"),
             quesail::documentGenerationRuleExample(QStringLiteral("temporal")), 0}
        };
        populateDocumentFields(starter);
        return;
    }
    populateDocumentFields(quesail::defaultDocumentFieldSpecs(currentDriver()));
}

void DataGeneratorPane::applyFieldsColumnWidths(bool relationalMode) {
    if (!fieldsTable_ || !fieldsTable_->horizontalHeader())
        return;
    auto *hdr = fieldsTable_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Interactive);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Stretch);
    hdr->setSectionResizeMode(4, QHeaderView::Interactive);

    fieldsTable_->resizeColumnToContents(0);
    fieldsTable_->resizeColumnToContents(1);
    fieldsTable_->resizeColumnToContents(2);
    fieldsTable_->resizeColumnToContents(4);

    fieldsTable_->setColumnWidth(0, qBound(110, fieldsTable_->columnWidth(0) + 12, 220));
    fieldsTable_->setColumnWidth(1, qBound(90, fieldsTable_->columnWidth(1) + 16, 160));
    fieldsTable_->setColumnWidth(2, qBound(120, fieldsTable_->columnWidth(2) + 28, 190));
    fieldsTable_->setColumnWidth(4, qBound(85, fieldsTable_->columnWidth(4) + (relationalMode ? 24 : 14), 130));
}

void DataGeneratorPane::scheduleLocalPreviewRefresh() {
    if (previewRefreshTimer_)
        previewRefreshTimer_->start();
    else
        refreshLocalPreviewSnippet();
}

void DataGeneratorPane::populateRelationalTableFields(const quesail::TableDefinition &def, const QJsonObject &overrideRules) {
    quesail::ui::populateRelationalFieldsTable(fieldsTable_, def, currentDriver(), overrideRules,
        [](const QString &k) { return relRuleLabelForKey(k); },
        [](const QString &d) { return distLabelForKey(d); });
    applyFieldsColumnWidths(true);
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

    for (const auto &f : fields)
        addCustomFieldRow(f);
    applyFieldsColumnWidths(false);
}

void DataGeneratorPane::addCustomFieldRow(const quesail::DocumentFieldSpec &spec) {
    const QSignalBlocker blocker(fieldsTable_);
    const int r = fieldsTable_->rowCount();
    fieldsTable_->insertRow(r);
    fieldsTable_->setItem(r, 0, new QTableWidgetItem(spec.name));

    const QString fieldType = spec.fieldType.isEmpty() ? QStringLiteral("keyword") : spec.fieldType;
    auto *typeItem = new QTableWidgetItem(fieldType);
    typeItem->setData(Qt::UserRole, fieldType);
    fieldsTable_->setItem(r, 1, typeItem);

    const QString ruleKey = spec.ruleKind.isEmpty() ? QStringLiteral("series") : spec.ruleKind;
    auto *ruleItem = new QTableWidgetItem(docRuleLabelForKey(ruleKey));
    ruleItem->setData(Qt::UserRole, ruleKey);
    fieldsTable_->setItem(r, 2, ruleItem);

    fieldsTable_->setItem(r, 3, new QTableWidgetItem(spec.ruleParam));
    fieldsTable_->setItem(r, 4, new QTableWidgetItem(QString::number(qBound(0, spec.nullPercent, 100))));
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
        if (const auto *typeItem = fieldsTable_->item(r, 1))
            f.fieldType = itemKeyOrText(typeItem);
        if (const auto *ruleItem = fieldsTable_->item(r, 2))
            f.ruleKind = itemKeyOrText(ruleItem);
        if (const auto *paramItem = fieldsTable_->item(r, 3))
            f.ruleParam = paramItem->text().trimmed();
        if (const auto *nullItem = fieldsTable_->item(r, 4))
            f.nullPercent = qBound(0, nullItem->text().trimmed().toInt(), 100);
        spec.fields.push_back(std::move(f));
    }
    return spec;
}

quesail::CatalogNode DataGeneratorPane::resolveSelectedObjectNode() const {
    const QString objText = objectSelect_ ? objectSelect_->currentText().trimmed() : QString{};
    if (objectSelect_ && !objText.isEmpty()) {
        const int curIdx = objectSelect_->currentIndex();
        if (curIdx >= 0 && objectSelect_->itemText(curIdx).trimmed() == objText) {
            const auto node = objectSelect_->itemData(curIdx).value<quesail::CatalogNode>();
            if (!node.object.isEmpty())
                return node;
        }
        for (int i = 0; i < objectSelect_->count(); ++i) {
            const auto node = objectSelect_->itemData(i).value<quesail::CatalogNode>();
            if (objectSelect_->itemText(i).trimmed() == objText ||
                (!node.object.isEmpty() && node.object == objText)) {
                if (!node.object.isEmpty())
                    return node;
            }
        }
    }
    const auto sc = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    const auto targetKind = currentTargetKind();
    quesail::CatalogNode node;
    node.database = sc.database;
    if (node.database.isEmpty() && profiles_) {
        const QString id = currentProfileId();
        for (const auto &p : *profiles_) {
            if (p.id == id) {
                node.database = p.database;
                break;
            }
        }
    }
    node.schema = sc.schema;
    if (node.schema.isEmpty() && schemaSelect_ && schemaSelect_->isVisible())
        node.schema = schemaSelect_->currentData().value<quesail::CatalogNode>().schema;
    node.object = objText;
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch)
        node.kind = QStringLiteral("searchIndex");
    else if (targetKind == quesail::DataGenerationTargetKind::MongoDb)
        node.kind = QStringLiteral("mongoCollection");
    else
        node.kind = QStringLiteral("table");
    return node;
}

quesail::TableTask DataGeneratorPane::buildRelationalTask(bool preview) const {
    quesail::TableTask task;
    task.action = quesail::TableAction::GenerateData;
    task.node = resolveSelectedObjectNode();
    const bool byCap = relSizeMode_->currentData().toString() == QLatin1String("capacity");
    task.generation.sizeMode = byCap ? quesail::GenerationSizeMode::Capacity : quesail::GenerationSizeMode::Rows;
    task.generation.size = relSizeInput_->text().trimmed();
    if (!byCap)
        task.maxRows = int(qBound<qint64>(1, relSizeInput_->text().trimmed().toLongLong(), quesail::maximumGenerationRows));
    task.generation.seed = quint64(qMax<qint64>(1, relSeedInput_->text().trimmed().toLongLong()));
    task.generation.preview = preview;
    const QString pol = relConflictPolicy_ ? relConflictPolicy_->currentData().toString() : QStringLiteral("retry");
    task.generation.conflictPolicy = pol == QLatin1String("skip") ? quesail::GenerationConflictPolicy::Skip
        : pol == QLatin1String("abort") ? quesail::GenerationConflictPolicy::AbortRollback
        : quesail::GenerationConflictPolicy::RegenerateRetry;
    const QString cm = relCommitMode_ ? relCommitMode_->currentData().toString() : QStringLiteral("batch_1000");
    task.generation.commitMode = cm == QLatin1String("single_tx")
        ? quesail::GenerationCommitMode::SingleTransaction : quesail::GenerationCommitMode::BatchCommit;
    task.generation.batchCommitRows = 1000;
    if (turboBar_) turboBar_->applyToRequest(task.generation);
    task.generationRules = quesail::ui::collectRelationalRulesFromTable(fieldsTable_);
    return task;
}

void DataGeneratorPane::refreshLocalPreviewSnippet() {
    if (isMultiTableMode()) {
        if (fullGeneratedScript_.isEmpty()) {
            previewEditor_->setPlainText(
                quesail::trText(QStringLiteral("-- 多表关联批量生成模式：已勾选 %1 张表，可点击“生成预览”或“开始生成”。"))
                    .arg(checkedMultiTableCount()));
        }
        return;
    }
    const auto targetKind = currentTargetKind();
    auto spec = buildDocumentSpec(true);
    if (spec.fields.isEmpty()) {
        previewEditor_->setPlainText({});
        return;
    }
    try {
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
            const auto formatted = quesail::tryFormatRelationalInsertSql(currentDriver(), node, def, qres, 5);
            previewEditor_->setPlainText(
                formatted.ok ? formatted.value
                             : quesail::trText(QStringLiteral("-- 预览生成失败：%1")).arg(formatted.error));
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
    } catch (const std::exception &e) {
        previewEditor_->setPlainText(
            quesail::trText(QStringLiteral("-- 预览生成失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DataGeneratorPane::startGeneration(bool preview) {
    if (running_) return;
    if (isMultiTableMode()) {
        startMultiTableGeneration(preview);
        return;
    }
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
        try {
            auto spec = buildDocumentSpec(true);
            const qint64 take = preview ? qMin(spec.count, qint64(5)) : qBound(qint64(1), spec.count, qint64(5000));
            const auto docs = quesail::generateDocumentBatch(spec, 0, int(take));
            const quesail::TableDefinition def = buildSyntheticRelationalTable(spec.targetObject, spec.fields);
            quesail::CatalogNode node;
            node.kind = QStringLiteral("table");
            node.database = spec.database;
            node.object = spec.targetObject.isEmpty() ? QStringLiteral("sample_table") : spec.targetObject;
            const auto formatted = quesail::tryFormatRelationalInsertSql(
                currentDriver(), node, def, documentsToQueryResult(spec.fields, docs), int(take));
            if (!formatted.ok) {
                statusLabel_->setError(quesail::trText(QStringLiteral("生成失败：%1")).arg(formatted.error));
                previewEditor_->setPlainText(quesail::trText(QStringLiteral("-- 生成失败：%1")).arg(formatted.error));
                updateActionStates();
                return;
            }
            const QString &sql = formatted.value;
            fullGeneratedScript_ = sql;
            previewEditor_->setPlainText(sql);
            statusLabel_->setSuccess(preview
                ? quesail::trText(QStringLiteral("已生成 %1 条 INSERT SQL 预览（未写入数据库）。")).arg(take)
                : quesail::trText(QStringLiteral("已生成 %1 条 INSERT SQL 脚本。")).arg(take));
            updateActionStates();
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            statusLabel_->setError(quesail::trText(QStringLiteral("生成失败：%1")).arg(msg));
            previewEditor_->setPlainText(quesail::trText(QStringLiteral("-- 生成失败：%1")).arg(msg));
            updateActionStates();
        }
        return;
    }

    if (wantsDirect && profile.readOnly) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("只读连接")), trText(QStringLiteral("当前连接处于只读模式，可切换为“仅生成脚本”输出方式。")));
        return;
    }
    if (wantsDirect && targetKind == quesail::DataGenerationTargetKind::Relational && turboBar_) { const auto chk = buildRelationalTask(false).generation; if (chk.sizeMode == quesail::GenerationSizeMode::Rows && !DataGeneratorTurboBar::confirmHighVolumeGeneration(this, chk.size.toLongLong(), turboBar_->selectedEngineLabel(), chk.fastLoadSessionOptions)) return; }

    if (cancel_) cancel_->store(true);
    cancel_ = quesail::cancellation();
    running_ = true;
    progressBar_->setVisible(true);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    statusLabel_->setStatus(preview ? trText(QStringLiteral("正在生成预览…")) : trText(QStringLiteral("正在执行数据生成…")), quesail::ui::StatusTone::Normal);
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;

    if (targetKind == quesail::DataGenerationTargetKind::Relational) {
        const quesail::TableTask task = buildRelationalTask(preview || relOutputMode_->currentData().toString() == QLatin1String("script"));
        const auto def = *relTableDef_;
        const auto scoped = quesail::scopeDatabase(profile, task.node);
        const bool scriptOnly = preview || relOutputMode_->currentData().toString() == QLatin1String("script");

        auto *worker = quesail::ui::createGuardedThread("data-generator", [guard, scoped, task, def, scriptOnly, token]() {
            quesail::TableTaskResult outcome;
            auto runStart = std::make_shared<QElapsedTimer>(); runStart->start();
            try {
                outcome = quesail::runTableTask(
                    scoped, task, token, {},
                    [guard, runStart](const quesail::TaskProgress &progress) {
                        const qint64 done = progress.done, total = progress.total, ms = qMax<qint64>(1, runStart->elapsed());
                        QMetaObject::invokeMethod(qApp, [guard, done, total, ms]() {
                            if (!guard || !guard->running_ || total <= 0) return;
                            guard->progressBar_->setValue(int(std::clamp(100.0 * double(done) / double(total), 0.0, 100.0)));
                            guard->statusLabel_->setStatus(quesail::trText(QStringLiteral("正在生成：%1 / %2 行 · %3 行/秒"))
                                .arg(QLocale().toString(done), QLocale().toString(total), QLocale().toString(qint64(double(done) * 1000.0 / double(ms)))), quesail::ui::StatusTone::Normal);
                        }, Qt::QueuedConnection);
                    });
            } catch (const std::exception &e) { outcome.error = QString::fromUtf8(e.what());
            } catch (...) { outcome.error = quesail::trText(QStringLiteral("未知内部异常")); }
            QString sqlPreview;
            if (!outcome.result.columns.isEmpty() && !outcome.result.rows.isEmpty()) sqlPreview = formatGenerationPreviewSql(scoped.driver, task.node, def, outcome.result, 128);
            QMetaObject::invokeMethod(qApp, [guard, outcome, sqlPreview, scriptOnly, id = scoped.id, taskNode = task.node, def]() {
                if (!guard) return;
                guard->running_ = false;
                guard->progressBar_->setVisible(false);
                if (!outcome.error.isEmpty()) {
                    guard->statusLabel_->setError(quesail::trText(QStringLiteral("生成失败：%1")).arg(outcome.error));
                    guard->showGenerationErrorDialog(quesail::trText(QStringLiteral("数据生成失败")), outcome.error, id, taskNode, def);
                } else {
                    if (!sqlPreview.isEmpty()) {
                        guard->fullGeneratedScript_ = sqlPreview;
                        guard->previewEditor_->setPlainText(sqlPreview);
                    }
                    guard->statusLabel_->setSuccess(outcome.report.isEmpty()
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
    const auto targetNodeSnapshot = activeNode_;

    auto *worker = quesail::ui::createGuardedThread("data-generator", [guard, profile, spec, preview, mongoshStyle, token, targetNodeSnapshot]() {
        quesail::DocumentGenerationResult res;
        try {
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
                                guard->statusLabel_->setStatus(quesail::trText(QStringLiteral("正在写入：%1 / %2 条"))
                                                                 .arg(QLocale().toString(done), QLocale().toString(total)), quesail::ui::StatusTone::Normal);
                            }
                        }, Qt::QueuedConnection);
                    });
            }
        } catch (const std::exception &e) {
            res.error = QString::fromUtf8(e.what());
        } catch (...) {
            res.error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        QMetaObject::invokeMethod(qApp, [guard, res, preview, spec, id = profile.id, targetNodeSnapshot]() {
            if (!guard) return;
            guard->running_ = false;
            guard->progressBar_->setVisible(false);
            if (!res.error.isEmpty()) {
                guard->statusLabel_->setError(quesail::trText(QStringLiteral("执行失败：%1")).arg(res.error));
                guard->showGenerationErrorDialog(
                    quesail::trText(QStringLiteral("数据生成失败")),
                    res.error,
                    id,
                    targetNodeSnapshot);
            } else {
                const QString display = !res.fullOutputScript.isEmpty() ? res.fullOutputScript : res.samplePreview;
                if (!display.isEmpty()) {
                    guard->fullGeneratedScript_ = display;
                    guard->previewEditor_->setPlainText(display);
                }
                guard->statusLabel_->setSuccess(preview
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
    statusLabel_->setStatus(trText(QStringLiteral("正在停止数据生成…")), quesail::ui::StatusTone::Normal);
}

void DataGeneratorPane::updateActionStates() {
    const bool busy = running_ || loadingSchema_ || sortingMultiTables_;
    const bool relationalCustom = currentTargetKind() == quesail::DataGenerationTargetKind::Relational;
    const bool multiMode = isMultiTableMode();
    const int checkedMulti = multiMode ? checkedMultiTableCount() : 0;
    const bool hasStore = !dataDirectory_.trimmed().isEmpty();

    if (relSizeMode_) relSizeMode_->setEnabled(!busy && !multiMode);
    if (relConflictPolicy_) relConflictPolicy_->setEnabled(!running_);
    if (relCommitMode_) relCommitMode_->setEnabled(!running_);
    if (schemaSelect_) schemaSelect_->setEnabled(!running_);
    if (objectSelect_) objectSelect_->setEnabled(!running_ && !multiMode);
    addFieldBtn_->setEnabled(!busy && !multiMode && !(relationalCustom && relTableLoaded_));
    removeFieldBtn_->setEnabled(!busy && !multiMode && !(relationalCustom && relTableLoaded_));
    resetFieldsBtn_->setEnabled(!busy && !multiMode);
    fieldsTable_->setEnabled(!multiMode || relTableLoaded_);
    previewBtn_->setEnabled(!busy && (multiMode ? checkedMulti > 0 : fieldsTable_->rowCount() > 0));
    runBtn_->setEnabled(!busy && (multiMode ? checkedMulti > 0 : fieldsTable_->rowCount() > 0));
    stopBtn_->setVisible(running_);
    stopBtn_->setEnabled(running_);
    esIdPrefix_->setEnabled(esIdStrategy_->currentData().toInt() == int(quesail::DocumentIdStrategy::SequentialPrefix));
    mongoIdPrefix_->setEnabled(mongoIdStrategy_->currentData().toInt() == int(quesail::DocumentIdStrategy::SequentialPrefix));
    copyPreviewBtn_->setEnabled(!previewEditor_->toPlainText().trimmed().isEmpty());
    exportScriptBtn_->setEnabled(!busy && (multiMode ? (checkedMulti > 0 || !previewEditor_->toPlainText().trimmed().isEmpty())
                                                     : fieldsTable_->rowCount() > 0));
    openTargetBtn_->setEnabled(!previewEditor_->toPlainText().trimmed().isEmpty());

    if (relMultiTableList_) {
        const bool hasTables = relMultiTableList_->rowCount() > 0;
        if (multiSelectAllBtn_) multiSelectAllBtn_->setEnabled(!busy && hasTables);
        if (multiSelectNoneBtn_) multiSelectNoneBtn_->setEnabled(!busy && hasTables);
        if (multiSelectRelatedBtn_) multiSelectRelatedBtn_->setEnabled(!busy && hasTables);
        if (multiApplyRowsBtn_) multiApplyRowsBtn_->setEnabled(!busy && hasTables);
        if (sortByFkBtn_) sortByFkBtn_->setEnabled(!running_ && hasTables && !currentProfileId().isEmpty());
    }
    if (presetSelect_) presetSelect_->setEnabled(!busy && hasStore);
    if (savePresetBtn_) savePresetBtn_->setEnabled(!busy && hasStore);
    const bool hasPreset = presetSelect_ && !presetSelect_->currentData().toString().isEmpty();
    if (loadPresetBtn_) loadPresetBtn_->setEnabled(!busy && hasStore && hasPreset);
    if (deletePresetBtn_) deletePresetBtn_->setEnabled(!busy && hasStore && hasPreset);
}

void DataGeneratorPane::copyPreview() {
    const QString text = !fullGeneratedScript_.isEmpty() ? fullGeneratedScript_ : previewEditor_->toPlainText();
    if (text.isEmpty()) return;
    if (auto *clip = QApplication::clipboard())
        clip->setText(text);
    statusLabel_->setSuccess(trText(QStringLiteral("已复制生成输出内容。")));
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
    statusLabel_->setSuccess(quesail::trText(QStringLiteral("已导出脚本：%1")).arg(QFileInfo(path).fileName()));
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
    statusLabel_->setSuccess(quesail::trText(QStringLiteral("已导入生成配置：%1")).arg(QFileInfo(path).fileName()));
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
    statusLabel_->setSuccess(quesail::trText(QStringLiteral("已导出配置：%1")).arg(QFileInfo(path).fileName()));
}

QJsonObject DataGeneratorPane::sessionState() const {
    const auto sc = schemaSelect_ && schemaSelect_->isVisible() ? schemaSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    return QJsonObject{{QStringLiteral("kind"), QStringLiteral("dataGenerator")},
        {QStringLiteral("profileId"), currentProfileId()},
        {QStringLiteral("database"), scopeSelect_->isVisible() ? scopeSelect_->currentText() : QString{}},
        {QStringLiteral("schema"), sc.schema},
        {QStringLiteral("object"), objectSelect_->currentText().trimmed()},
        {QStringLiteral("preset"), presetSelect_ ? presetSelect_->currentData().toString() : QString{}},
        {QStringLiteral("presetSnapshot"), buildPresetJson(QStringLiteral("__session__"))},
        {QStringLiteral("turbo"), turboBar_ ? turboBar_->toJson() : QJsonObject{}},
        {QStringLiteral("spec"), quesail::serializeDocumentGenerationSpec(buildDocumentSpec(false))}
    };
}

void DataGeneratorPane::restoreView(const QJsonObject &state) {
    const QString pid = state.value(QLatin1String("profileId")).toString();
    quesail::CatalogNode node;
    node.database = state.value(QLatin1String("database")).toString();
    node.schema = state.value(QLatin1String("schema")).toString();
    node.object = state.value(QLatin1String("object")).toString();
    configureTarget(pid, node, false);
    const QJsonObject snap = state.value(QLatin1String("presetSnapshot")).toObject();
    if (!snap.isEmpty()) applyPresetJson(snap);
    if (turboBar_) turboBar_->loadFromJson(state.value(QLatin1String("turbo")).toObject());
    const QString presetName = state.value(QLatin1String("preset")).toString();
    if (!presetName.isEmpty() && presetSelect_) {
        if (const int idx = presetSelect_->findData(presetName); idx >= 0) { const QSignalBlocker b(presetSelect_); presetSelect_->setCurrentIndex(idx); }
    }
    updateActionStates();
}

void DataGeneratorPane::refreshPresetList(const QString &selectName) {
    if (!presetSelect_)
        return;
    const QString prevName = !selectName.isEmpty() ? selectName : presetSelect_->currentData().toString();
    const QSignalBlocker blocker(presetSelect_);
    presetSelect_->clear();
    if (dataDirectory_.trimmed().isEmpty()) {
        presetSelect_->addItem(trText(QStringLiteral("暂无已保存方案")), QString{});
        return;
    }
    QJsonObject entries;
    try {
        const quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        entries = quesail::dataGeneratorPresets(store);
    } catch (const std::exception &) {
        entries = {};
    }
    if (entries.isEmpty()) {
        presetSelect_->addItem(trText(QStringLiteral("暂无已保存方案")), QString{});
        return;
    }
    QStringList names = entries.keys();
    names.sort(Qt::CaseInsensitive);
    for (const QString &name : names)
        presetSelect_->addItem(name, name);
    if (!prevName.isEmpty()) {
        const int idx = presetSelect_->findData(prevName);
        presetSelect_->setCurrentIndex(idx);
    } else {
        presetSelect_->setCurrentIndex(-1);
    }
}

QJsonObject DataGeneratorPane::buildPresetJson(const QString &name) const {
    const auto targetKind = currentTargetKind();
    QJsonObject config;
    if (targetKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        config = QJsonObject{
            {QStringLiteral("count"), esCountInput_->text().trimmed().toLongLong()},
            {QStringLiteral("seed"), esSeedInput_->text().trimmed()},
            {QStringLiteral("batchSize"), esBatchInput_->text().trimmed().toInt()},
            {QStringLiteral("idStrategy"), esIdStrategy_->currentData().toInt()},
            {QStringLiteral("idPrefix"), esIdPrefix_->text().trimmed()},
            {QStringLiteral("esRefreshPolicy"), esRefreshPolicy_->currentData().toString()},
            {QStringLiteral("esRoutingField"), esRoutingField_->text().trimmed()},
            {QStringLiteral("outputMode"), esOutputMode_->currentData().toString()}
        };
    } else if (targetKind == quesail::DataGenerationTargetKind::MongoDb) {
        config = QJsonObject{
            {QStringLiteral("count"), mongoCountInput_->text().trimmed().toLongLong()},
            {QStringLiteral("seed"), mongoSeedInput_->text().trimmed()},
            {QStringLiteral("batchSize"), mongoBatchInput_->text().trimmed().toInt()},
            {QStringLiteral("idStrategy"), mongoIdStrategy_->currentData().toInt()},
            {QStringLiteral("idPrefix"), mongoIdPrefix_->text().trimmed()},
            {QStringLiteral("mongoOrdered"), mongoOrderedCheck_->isChecked()},
            {QStringLiteral("outputMode"), mongoOutputMode_->currentData().toString()}
        };
    } else {
        QJsonArray multiTables;
        if (relMultiTableList_) {
            for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
                const auto *nameItem = relMultiTableList_->item(r, 0);
                if (!nameItem) continue;
                const auto node = nameItem->data(Qt::UserRole).value<quesail::CatalogNode>();
                const qint64 rowCount = relMultiTableList_->item(r, 1)
                    ? relMultiTableList_->item(r, 1)->text().trimmed().toLongLong()
                    : defaultMultiTableRowCount();
                multiTables.append(QJsonObject{
                    {QStringLiteral("table"), node.object.isEmpty() ? nameItem->text().trimmed() : node.object},
                    {QStringLiteral("schema"), node.schema},
                    {QStringLiteral("checked"), nameItem->checkState() == Qt::Checked},
                    {QStringLiteral("rows"), rowCount > 0 ? rowCount : defaultMultiTableRowCount()}
                });
            }
        }
        QJsonObject multiRules;
        for (auto it = multiTableRuleOverrides_.cbegin(); it != multiTableRuleOverrides_.cend(); ++it) multiRules.insert(it.key(), it.value());
        config = QJsonObject{
            {QStringLiteral("relMode"), isMultiTableMode() ? QStringLiteral("multi") : QStringLiteral("single")},
            {QStringLiteral("sizeMode"), relSizeMode_->currentData().toString()},
            {QStringLiteral("size"), relSizeInput_->text().trimmed()},
            {QStringLiteral("seed"), relSeedInput_->text().trimmed()},
            {QStringLiteral("outputMode"), relOutputMode_->currentData().toString()},
            {QStringLiteral("conflictPolicy"), relConflictPolicy_ ? relConflictPolicy_->currentData().toString() : QStringLiteral("retry")},
            {QStringLiteral("commitMode"), relCommitMode_ ? relCommitMode_->currentData().toString() : QStringLiteral("batch_1000")},
            {QStringLiteral("multiTables"), multiTables},
            {QStringLiteral("multiTableRules"), multiRules}
        };
    }

    QJsonArray fieldsArr;
    for (int r = 0; r < fieldsTable_->rowCount(); ++r) {
        const auto *nameItem = fieldsTable_->item(r, 0);
        if (!nameItem || nameItem->text().trimmed().isEmpty()) continue;
        QJsonObject entry;
        entry.insert(QStringLiteral("name"), nameItem->text().trimmed());
        if (const auto *typeItem = fieldsTable_->item(r, 1))
            entry.insert(QStringLiteral("fieldType"), itemKeyOrText(typeItem));
        if (const auto *ruleItem = fieldsTable_->item(r, 2))
            entry.insert(QStringLiteral("ruleKind"), itemKeyOrText(ruleItem));
        if (const auto *paramItem = fieldsTable_->item(r, 3))
            entry.insert(QStringLiteral("ruleParam"), paramItem->text().trimmed());
        if (relTableLoaded_) {
            if (const auto *distItem = fieldsTable_->item(r, 4))
                entry.insert(QStringLiteral("distribution"), itemKeyOrText(distItem));
        } else if (const auto *nullItem = fieldsTable_->item(r, 4)) {
            entry.insert(QStringLiteral("nullPercent"), qBound(0, nullItem->text().trimmed().toInt(), 100));
        }
        fieldsArr.append(entry);
    }

    return QJsonObject{
        {QStringLiteral("format"), QStringLiteral("quesail-data-generator-preset")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("name"), name.trimmed()},
        {QStringLiteral("targetKind"), targetKindKey(targetKind)},
        {QStringLiteral("driver"), quesail::databaseKindKey(currentDriver())},
        {QStringLiteral("scope"), scopeSelect_->isVisible() ? scopeSelect_->currentText() : QString{}},
        {QStringLiteral("object"), objectSelect_->currentText().trimmed()},
        {QStringLiteral("config"), config},
        {QStringLiteral("fields"), fieldsArr}
    };
}

void DataGeneratorPane::applyPresetJson(const QJsonObject &preset) {
    applyingPreset_ = true;
    const auto restorePresetFlag = qScopeGuard([this] { applyingPreset_ = false; });
    const QString tk = preset.value(QLatin1String("targetKind")).toString(QStringLiteral("relational"));
    quesail::DataGenerationTargetKind desiredKind = quesail::DataGenerationTargetKind::Relational;
    if (tk == QLatin1String("elasticsearch"))
        desiredKind = quesail::DataGenerationTargetKind::Elasticsearch;
    else if (tk == QLatin1String("mongodb"))
        desiredKind = quesail::DataGenerationTargetKind::MongoDb;

    const QString desiredDriver = preset.value(QLatin1String("driver")).toString();
    const QString desiredScope = preset.value(QLatin1String("scope")).toString();
    const QString desiredObject = preset.value(QLatin1String("object")).toString();

    if (currentTargetKind() != desiredKind && profiles_ && connectionSelect_) {
        int matchIdx = -1;
        for (int i = 0; i < connectionSelect_->count(); ++i) {
            const QString pid = connectionSelect_->itemData(i).toString();
            if (pid.isEmpty()) continue;
            for (const auto &p : *profiles_) {
                if (p.id != pid) continue;
                if (!desiredDriver.isEmpty() && quesail::databaseKindKey(p.driver) == desiredDriver) {
                    matchIdx = i;
                    break;
                }
                if (matchIdx < 0 && quesail::dataGenerationTargetKind(p.driver) == desiredKind)
                    matchIdx = i;
            }
            if (matchIdx >= 0 && !desiredDriver.isEmpty())
                break;
        }
        if (matchIdx >= 0) {
            pendingDesiredScope_ = desiredScope;
            pendingDesiredObject_ = desiredObject;
            connectionSelect_->setCurrentIndex(matchIdx);
        }
    } else if (!desiredScope.isEmpty() && scopeSelect_->isVisible()) {
        int exactIdx = -1;
        int foldedIdx = -1;
        for (int i = 0; i < scopeSelect_->count(); ++i) {
            const auto sc = scopeSelect_->itemData(i).value<quesail::CatalogNode>();
            const QString text = scopeSelect_->itemText(i);
            if (exactIdx < 0 &&
                (text == desiredScope || sc.database == desiredScope || sc.schema == desiredScope)) {
                exactIdx = i;
                break;
            }
            if (foldedIdx < 0 &&
                (text.compare(desiredScope, Qt::CaseInsensitive) == 0 ||
                 sc.database.compare(desiredScope, Qt::CaseInsensitive) == 0 ||
                 sc.schema.compare(desiredScope, Qt::CaseInsensitive) == 0)) {
                foldedIdx = i;
            }
        }
        const int targetIdx = exactIdx >= 0 ? exactIdx : foldedIdx;
        if (targetIdx >= 0 && scopeSelect_->currentIndex() != targetIdx) {
            pendingDesiredObject_ = desiredObject;
            scopeSelect_->setCurrentIndex(targetIdx);
        }
    }

    relTableLoaded_ = false;
    relTableDef_.reset();
    fullGeneratedScript_.clear();
    {
        const QSignalBlocker objBlocker(objectSelect_);
        int objIdx = -1;
        if (!desiredObject.isEmpty()) {
            objIdx = objectSelect_->findText(desiredObject, Qt::MatchFixedString | Qt::MatchCaseSensitive);
            if (objIdx < 0)
                objIdx = objectSelect_->findText(desiredObject, Qt::MatchFixedString);
        }
        if (objIdx >= 0)
            objectSelect_->setCurrentIndex(objIdx);
        else
            objectSelect_->setEditText(desiredObject);
    }

    const QJsonObject cfg = preset.value(QLatin1String("config")).toObject();
    if (desiredKind == quesail::DataGenerationTargetKind::Elasticsearch) {
        if (cfg.contains(QLatin1String("count")))
            esCountInput_->setText(QString::number(qMax<qint64>(1, cfg.value(QLatin1String("count")).toVariant().toLongLong())));
        if (cfg.contains(QLatin1String("seed")))
            esSeedInput_->setText(cfg.value(QLatin1String("seed")).toVariant().toString());
        if (cfg.contains(QLatin1String("batchSize")))
            esBatchInput_->setText(QString::number(qBound(1, cfg.value(QLatin1String("batchSize")).toInt(500), 5000)));
        if (cfg.contains(QLatin1String("idStrategy"))) {
            const int idx = esIdStrategy_->findData(cfg.value(QLatin1String("idStrategy")).toInt());
            if (idx >= 0) esIdStrategy_->setCurrentIndex(idx);
        }
        if (cfg.contains(QLatin1String("idPrefix")))
            esIdPrefix_->setText(cfg.value(QLatin1String("idPrefix")).toString());
        if (cfg.contains(QLatin1String("esRefreshPolicy"))) {
            const int idx = esRefreshPolicy_->findData(cfg.value(QLatin1String("esRefreshPolicy")).toString());
            if (idx >= 0) esRefreshPolicy_->setCurrentIndex(idx);
        }
        if (cfg.contains(QLatin1String("esRoutingField")))
            esRoutingField_->setText(cfg.value(QLatin1String("esRoutingField")).toString());
        if (cfg.contains(QLatin1String("outputMode"))) {
            const int idx = esOutputMode_->findData(cfg.value(QLatin1String("outputMode")).toString());
            if (idx >= 0) esOutputMode_->setCurrentIndex(idx);
        }
    } else if (desiredKind == quesail::DataGenerationTargetKind::MongoDb) {
        if (cfg.contains(QLatin1String("count")))
            mongoCountInput_->setText(QString::number(qMax<qint64>(1, cfg.value(QLatin1String("count")).toVariant().toLongLong())));
        if (cfg.contains(QLatin1String("seed")))
            mongoSeedInput_->setText(cfg.value(QLatin1String("seed")).toVariant().toString());
        if (cfg.contains(QLatin1String("batchSize")))
            mongoBatchInput_->setText(QString::number(qBound(1, cfg.value(QLatin1String("batchSize")).toInt(500), 5000)));
        if (cfg.contains(QLatin1String("idStrategy"))) {
            const int idx = mongoIdStrategy_->findData(cfg.value(QLatin1String("idStrategy")).toInt());
            if (idx >= 0) mongoIdStrategy_->setCurrentIndex(idx);
        }
        if (cfg.contains(QLatin1String("idPrefix")))
            mongoIdPrefix_->setText(cfg.value(QLatin1String("idPrefix")).toString());
        if (cfg.contains(QLatin1String("mongoOrdered")))
            mongoOrderedCheck_->setChecked(cfg.value(QLatin1String("mongoOrdered")).toBool(true));
        if (cfg.contains(QLatin1String("outputMode"))) {
            const int idx = mongoOutputMode_->findData(cfg.value(QLatin1String("outputMode")).toString());
            if (idx >= 0) mongoOutputMode_->setCurrentIndex(idx);
        }
    } else {
        if (cfg.contains(QLatin1String("sizeMode"))) {
            const int idx = relSizeMode_->findData(cfg.value(QLatin1String("sizeMode")).toString());
            if (idx >= 0) relSizeMode_->setCurrentIndex(idx);
        }
        if (cfg.contains(QLatin1String("size")))
            relSizeInput_->setText(cfg.value(QLatin1String("size")).toString());
        if (cfg.contains(QLatin1String("seed")))
            relSeedInput_->setText(cfg.value(QLatin1String("seed")).toVariant().toString());
        if (cfg.contains(QLatin1String("outputMode"))) { if (const int idx = relOutputMode_->findData(cfg.value(QLatin1String("outputMode")).toString()); idx >= 0) relOutputMode_->setCurrentIndex(idx); }
        if (cfg.contains(QLatin1String("conflictPolicy")) && relConflictPolicy_) { if (const int idx = relConflictPolicy_->findData(cfg.value(QLatin1String("conflictPolicy")).toString()); idx >= 0) relConflictPolicy_->setCurrentIndex(idx); }
        if (cfg.contains(QLatin1String("commitMode")) && relCommitMode_) { if (const int idx = relCommitMode_->findData(cfg.value(QLatin1String("commitMode")).toString()); idx >= 0) relCommitMode_->setCurrentIndex(idx); }
        if (cfg.contains(QLatin1String("multiTableRules"))) { multiTableRuleOverrides_.clear(); const auto mr = cfg.value(QLatin1String("multiTableRules")).toObject(); for (auto it = mr.begin(); it != mr.end(); ++it) if (it.value().isObject()) multiTableRuleOverrides_.insert(it.key(), it.value().toObject()); }
        const QString relMode = cfg.value(QLatin1String("relMode")).toString(QStringLiteral("single"));
        if (relGenMode_) {
            const QSignalBlocker blocker(relGenMode_);
            const int idx = relGenMode_->findData(relMode);
            if (idx >= 0) relGenMode_->setCurrentIndex(idx);
        }
        pendingMultiTablePreset_ = cfg.value(QLatin1String("multiTables")).toArray();
        if (!pendingMultiTablePreset_.isEmpty()) multiTableSelectionTouched_ = true;
        if (!pendingMultiTablePreset_.isEmpty() && relMultiTableList_ && relMultiTableList_->rowCount() > 0)
            syncMultiTableListFromAvailable();
        updateRelationalModeUi();
    }

    const QJsonArray fieldsArr = preset.value(QLatin1String("fields")).toArray();
    if (!fieldsArr.isEmpty()) {
        QVector<quesail::DocumentFieldSpec> specs;
        specs.reserve(fieldsArr.size());
        for (const auto &v : fieldsArr) {
            if (!v.isObject()) continue;
            const auto o = v.toObject();
            quesail::DocumentFieldSpec f;
            f.name = o.value(QLatin1String("name")).toString();
            f.fieldType = o.value(QLatin1String("fieldType")).toString(QStringLiteral("keyword"));
            f.ruleKind = o.value(QLatin1String("ruleKind")).toString(QStringLiteral("series"));
            f.ruleParam = o.value(QLatin1String("ruleParam")).toString();
            f.nullPercent = qBound(0, o.value(QLatin1String("nullPercent")).toInt(0), 100);
            if (!f.name.trimmed().isEmpty())
                specs.push_back(std::move(f));
        }
        if (!specs.isEmpty())
            populateDocumentFields(specs);
    }

    refreshLocalPreviewSnippet();
    updateActionStates();
}

void DataGeneratorPane::saveCurrentPreset() {
    if (dataDirectory_.trimmed().isEmpty())
        return;
    const QString defaultName = objectSelect_->currentText().trimmed();
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, trText(QStringLiteral("保存生成方案")),
        trText(QStringLiteral("方案名称")), QLineEdit::Normal, defaultName, &ok).trimmed();
    if (!ok)
        return;
    if (name.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("保存方案失败")),
                                            trText(QStringLiteral("方案名称不能为空。")));
        return;
    }
    try {
        const QJsonObject preset = buildPresetJson(name);
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        if (!quesail::saveDataGeneratorPreset(store, name, preset, false)) {
            if (quesail::ui::MessageDialog::question(
                    this, trText(QStringLiteral("覆盖方案")),
                    trText(QStringLiteral("已存在同名方案，是否覆盖？")),
                    QMessageBox::Yes | QMessageBox::Cancel,
                    QMessageBox::Cancel) != QMessageBox::Yes) {
                return;
            }
            quesail::saveDataGeneratorPreset(store, name, preset, true);
        }
        refreshPresetList(name);
        statusLabel_->setSuccess(quesail::trText(QStringLiteral("已保存生成方案：%1")).arg(name));
        updateActionStates();
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("保存方案失败")),
                                            QString::fromUtf8(e.what()));
    }
}

void DataGeneratorPane::loadSelectedPreset() {
    if (dataDirectory_.trimmed().isEmpty() || !presetSelect_)
        return;
    const QString name = presetSelect_->currentData().toString();
    if (name.isEmpty())
        return;
    try {
        const quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        const QJsonObject entries = quesail::dataGeneratorPresets(store);
        if (!entries.contains(name)) {
            refreshPresetList();
            updateActionStates();
            quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("加载方案失败")),
                                                quesail::trText(QStringLiteral("未找到名为“%1”的方案。")).arg(name));
            return;
        }
        applyPresetJson(entries.value(name).toObject());
        statusLabel_->setSuccess(quesail::trText(QStringLiteral("已加载生成方案：%1")).arg(name));
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("加载方案失败")),
                                            QString::fromUtf8(e.what()));
    }
}

void DataGeneratorPane::deleteSelectedPreset() {
    if (dataDirectory_.trimmed().isEmpty() || !presetSelect_)
        return;
    const QString name = presetSelect_->currentData().toString();
    if (name.isEmpty())
        return;
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        if (quesail::deleteDataGeneratorPreset(store, name)) {
            refreshPresetList();
            statusLabel_->setSuccess(quesail::trText(QStringLiteral("已删除生成方案：%1")).arg(name));
        }
        updateActionStates();
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("删除方案失败")),
                                            QString::fromUtf8(e.what()));
    }
}

bool DataGeneratorPane::isMultiTableMode() const {
    return currentTargetKind() == quesail::DataGenerationTargetKind::Relational &&
           relGenMode_ &&
           relGenMode_->currentData().toString() == QLatin1String("multi");
}

void DataGeneratorPane::emitTabTitle() {
    emit tabTitleChanged(quesail::ui::formatDataGeneratorTabTitle(
        isMultiTableMode(), checkedMultiTableCount(), activeNode_,
        scopeSelect_ && scopeSelect_->isVisible() ? scopeSelect_->currentText() : QString{},
        objectSelect_ ? objectSelect_->currentText() : QString{}));
}

void DataGeneratorPane::updateFieldsHeaderTitle(const quesail::TableDefinition *def) {
    if (!fieldsTitleLabel_) return;
    QString title = trText(QStringLiteral("字段生成规则"));
    if (def && !def->node.object.isEmpty()) {
        const QString name = (!def->node.schema.isEmpty() && def->node.schema != QLatin1String("main"))
            ? (def->node.schema + QLatin1Char('.') + def->node.object) : def->node.object;
        title += QStringLiteral(" · ") + name;
        if (const int t = quesail::ui::countEnabledTriggersOnTable(*def); t > 0)
            title += quesail::trText(QStringLiteral("（%1 个启用触发器）")).arg(t);
    }
    fieldsTitleLabel_->setText(title);
}

void DataGeneratorPane::saveActiveMultiTableRules() {
    if (editingMultiTableKey_.isEmpty() || !relTableLoaded_ || !relTableDef_ || !fieldsTable_) return;
    multiTableRuleOverrides_.insert(editingMultiTableKey_, quesail::ui::collectRelationalRulesFromTable(fieldsTable_));
    if (!relMultiTableList_) return;
    const QSignalBlocker blocker(relMultiTableList_);
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        auto *item0 = relMultiTableList_->item(r, 0);
        if (!item0) continue;
        if (multiTableNodeKey(item0->data(Qt::UserRole).value<quesail::CatalogNode>()) == editingMultiTableKey_) {
            if (auto *st = relMultiTableList_->item(r, 4)) st->setText(trText(QStringLiteral("已自定义")));
            break;
        }
    }
}

void DataGeneratorPane::onMultiTableRowSelectionChanged() {
    if (!isMultiTableMode() || switchingMultiTableRow_ || !relMultiTableList_) return;
    const int row = relMultiTableList_->currentRow();
    if (row < 0 || row >= relMultiTableList_->rowCount()) return;
    auto *item0 = relMultiTableList_->item(row, 0);
    if (!item0) return;
    const auto node = item0->data(Qt::UserRole).value<quesail::CatalogNode>();
    const QString newKey = multiTableNodeKey(node);
    if (newKey.isEmpty() || (newKey == editingMultiTableKey_ && relTableLoaded_)) return;
    if (!editingMultiTableKey_.isEmpty() && relTableLoaded_ && relTableDef_ && multiTableRuleOverrides_.contains(editingMultiTableKey_))
        saveActiveMultiTableRules();
    displayMultiTableRowFields(node);
}

void DataGeneratorPane::displayMultiTableRowFields(const quesail::CatalogNode &node) {
    const QString key = multiTableNodeKey(node);
    editingMultiTableKey_ = key;
    if (relCachedTableDefs_.contains(key)) {
        switchingMultiTableRow_ = true;
        const auto def = relCachedTableDefs_.value(key);
        relTableDef_ = def; relTableLoaded_ = true;
        populateRelationalTableFields(def, multiTableRuleOverrides_.value(key));
        updateFieldsHeaderTitle(&def);
        switchingMultiTableRow_ = false;
        updateActionStates();
        return;
    }
    const auto profOpt = resolveSelectedProfile(false);
    if (!profOpt) return;
    const auto profile = *profOpt;
    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const quint64 connSeq = connectionRequestSeq_;
    auto *worker = QThread::create([guard, profile, node, key, token, connSeq]() {
        std::optional<quesail::TableDefinition> def; QString err;
        try {
            const auto scoped = quesail::scopeDatabase(profile, node);
            auto db = quesail::connectDatabase(scoped);
            def = quesail::readTableDefinition(*db, scoped, node, token, true);
        } catch (const std::exception &e) { err = QString::fromUtf8(e.what()); }
        catch (...) { err = quesail::trText(QStringLiteral("未知内部异常")); }
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, key, def, err, connSeq]() {
            if (!guard || guard->connectionRequestSeq_ != connSeq || guard->currentProfileId() != profileId || !def) return;
            guard->relCachedTableDefs_.insert(key, *def);
            if (guard->isMultiTableMode() && guard->editingMultiTableKey_ == key) {
                guard->switchingMultiTableRow_ = true;
                guard->relTableDef_ = *def; guard->relTableLoaded_ = true;
                guard->populateRelationalTableFields(*def, guard->multiTableRuleOverrides_.value(key));
                guard->updateFieldsHeaderTitle(&(*def));
                guard->switchingMultiTableRow_ = false;
                guard->updateActionStates();
            }
        }, Qt::QueuedConnection);
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    activeWorkers_.append(worker);
    connect(worker, &QThread::finished, this, [this, worker] { activeWorkers_.removeOne(worker); worker->deleteLater(); });
    worker->start();
}

void DataGeneratorPane::updateRelationalModeUi() {
    const bool multi = isMultiTableMode();
    if (relMultiTablePanel_) relMultiTablePanel_->setVisible(multi);
    if (multi && relSizeMode_) { const QSignalBlocker b(relSizeMode_); if (const int i = relSizeMode_->findData(QStringLiteral("rows")); i >= 0) relSizeMode_->setCurrentIndex(i); }
    if (multi && !running_ && !sortingMultiTables_ && !applyingPreset_ && relMultiTableList_ && relMultiTableList_->rowCount() > 0 && relCachedTableDefs_.isEmpty())
        sortMultiTablesByForeignKeysAsync(false);
    if (multi && relMultiTableList_ && relMultiTableList_->rowCount() > 0 && relMultiTableList_->currentRow() < 0)
        relMultiTableList_->selectRow(0);
    if (!multi) updateFieldsHeaderTitle(relTableDef_ ? &(*relTableDef_) : nullptr);
    emitTabTitle();
    refreshLocalPreviewSnippet();
}

qint64 DataGeneratorPane::defaultMultiTableRowCount() const {
    bool ok = false;
    const qint64 n = relSizeInput_ ? relSizeInput_->text().trimmed().toLongLong(&ok) : 100;
    return ok && n > 0 ? qBound<qint64>(1, n, quesail::maximumGenerationRows) : 100;
}

void DataGeneratorPane::syncMultiTableListFromAvailable() {
    if (!relMultiTableList_)
        return;

    QHash<QString, QPair<Qt::CheckState, qint64>> preserved;
    QHash<QString, bool> customFlag;
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        const auto *item0 = relMultiTableList_->item(r, 0);
        const auto *item1 = relMultiTableList_->item(r, 1);
        if (!item0) continue;
        const auto node = item0->data(Qt::UserRole).value<quesail::CatalogNode>();
        const QString key = multiTableNodeKey(node);
        const qint64 cnt = item1 ? item1->text().trimmed().toLongLong() : defaultMultiTableRowCount();
        preserved.insert(key, {item0->checkState(), cnt > 0 ? cnt : defaultMultiTableRowCount()});
        customFlag.insert(key, item1 && item1->data(Qt::UserRole + 1).toBool());
    }

    QHash<QString, QPair<bool, qint64>> presetOverrides;
    QHash<QString, QPair<bool, qint64>> foldedPresetOverrides;
    if (!pendingMultiTablePreset_.isEmpty() && !relAvailableTables_.isEmpty()) {
        for (const auto &v : pendingMultiTablePreset_) {
            if (!v.isObject()) continue;
            const auto o = v.toObject();
            quesail::CatalogNode n;
            n.schema = o.value(QLatin1String("schema")).toString();
            n.object = o.value(QLatin1String("table")).toString();
            const qint64 cnt = o.value(QLatin1String("rows")).toVariant().toLongLong();
            const bool chk = o.value(QLatin1String("checked")).toBool(true);
            const QPair<bool, qint64> entry{chk, cnt > 0 ? cnt : defaultMultiTableRowCount()};
            presetOverrides.insert(multiTableNodeKey(n), entry);
            presetOverrides.insert(n.object.trimmed(), entry);
            foldedPresetOverrides.insert(multiTableNodeKey(n).toCaseFolded(), entry);
            foldedPresetOverrides.insert(n.object.trimmed().toCaseFolded(), entry);
        }
        pendingMultiTablePreset_ = QJsonArray{};
    }

    const bool driverCaseSensitive = quesail::isCaseSensitiveTableIdentifierDriver(currentDriver());
    QHash<QString, int> foldedAvailCounts;
    for (const auto &node : relAvailableTables_) {
        const QString folded = node.object.trimmed().toCaseFolded();
        foldedAvailCounts[folded] = foldedAvailCounts.value(folded, 0) + 1;
    }

    const QSignalBlocker blocker(relMultiTableList_);
    relMultiTableList_->setRowCount(relAvailableTables_.size());
    const qint64 defCount = defaultMultiTableRowCount();
    const quesail::CatalogNode scopeNode = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    for (int r = 0; r < relAvailableTables_.size(); ++r) {
        const auto &node = relAvailableTables_.at(r);
        const QString key = multiTableNodeKey(node);
        const QString objExact = node.object.trimmed();
        const QString foldedKey = key.toCaseFolded();
        const QString foldedObj = objExact.toCaseFolded();
        const bool allowFoldedFallback = !driverCaseSensitive && foldedAvailCounts.value(foldedObj, 0) <= 1;
        Qt::CheckState state = Qt::Unchecked;
        qint64 rows = defCount;
        bool isCustom = false;
        if (presetOverrides.contains(key)) {
            const auto ov = presetOverrides.value(key);
            state = ov.first ? Qt::Checked : Qt::Unchecked;
            rows = ov.second;
            isCustom = true;
        } else if (presetOverrides.contains(objExact)) {
            const auto ov = presetOverrides.value(objExact);
            state = ov.first ? Qt::Checked : Qt::Unchecked;
            rows = ov.second;
            isCustom = true;
        } else if (allowFoldedFallback && foldedPresetOverrides.contains(foldedKey)) {
            const auto ov = foldedPresetOverrides.value(foldedKey);
            state = ov.first ? Qt::Checked : Qt::Unchecked;
            rows = ov.second;
            isCustom = true;
        } else if (allowFoldedFallback && foldedPresetOverrides.contains(foldedObj)) {
            const auto ov = foldedPresetOverrides.value(foldedObj);
            state = ov.first ? Qt::Checked : Qt::Unchecked;
            rows = ov.second;
            isCustom = true;
        } else if (preserved.contains(key)) {
            state = preserved.value(key).first;
            rows = preserved.value(key).second;
            isCustom = customFlag.value(key, false);
        }

        auto *nameItem = new QTableWidgetItem(relationalObjectLabel(node, scopeNode));
        nameItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        nameItem->setCheckState(state);
        nameItem->setData(Qt::UserRole, QVariant::fromValue(node));
        relMultiTableList_->setItem(r, 0, nameItem);

        auto *countItem = new QTableWidgetItem(QString::number(rows));
        countItem->setFlags(Qt::ItemIsEditable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        countItem->setData(Qt::UserRole + 1, isCustom);
        relMultiTableList_->setItem(r, 1, countItem);

        auto *orderItem = new QTableWidgetItem(QStringLiteral("-"));
        orderItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        relMultiTableList_->setItem(r, 2, orderItem);

        auto *fkItem = new QTableWidgetItem(trText(QStringLiteral("未解析")));
        fkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        relMultiTableList_->setItem(r, 3, fkItem);
        auto *ruleStateItem = new QTableWidgetItem(multiTableRuleOverrides_.contains(key) ? trText(QStringLiteral("已自定义")) : trText(QStringLiteral("默认")));
        ruleStateItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        relMultiTableList_->setItem(r, 4, ruleStateItem);
    }

    if (relMultiOrderHint_) {
        relMultiOrderHint_->setText(relAvailableTables_.isEmpty()
            ? trText(QStringLiteral("当前库 / Schema 暂未发现可生成的数据表。"))
            : trText(QStringLiteral("提示：可点击“按外键排序”自动解析父子表拓扑顺序并校验外键依赖。")));
    }
}

void DataGeneratorPane::applyDefaultRowCountToMultiTables(bool onlyNonCustom) {
    if (!relMultiTableList_)
        return;
    const qint64 defCount = defaultMultiTableRowCount();
    const QSignalBlocker blocker(relMultiTableList_);
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        auto *countItem = relMultiTableList_->item(r, 1);
        if (!countItem) continue;
        if (onlyNonCustom && countItem->data(Qt::UserRole + 1).toBool())
            continue;
        countItem->setText(QString::number(defCount));
        if (!onlyNonCustom)
            countItem->setData(Qt::UserRole + 1, false);
    }
}

int DataGeneratorPane::checkedMultiTableCount() const {
    if (!relMultiTableList_)
        return 0;
    int count = 0;
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        const auto *item = relMultiTableList_->item(r, 0);
        if (item && item->checkState() == Qt::Checked)
            ++count;
    }
    return count;
}

void DataGeneratorPane::sortMultiTablesByForeignKeysAsync(bool authenticateIfNeeded) {
    if (running_ || (!authenticateIfNeeded && sortingMultiTables_) || !relMultiTableList_ || relMultiTableList_->rowCount() == 0)
        return;
    const auto profOpt = resolveSelectedProfile(authenticateIfNeeded);
    if (!profOpt) {
        if (authenticateIfNeeded)
            statusLabel_->setWarning(trText(QStringLiteral("请先选择有效的关系型数据库连接。")));
        return;
    }
    const auto profile = *profOpt;
    QVector<quesail::CatalogNode> nodes;
    nodes.reserve(relMultiTableList_->rowCount());
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        const auto *item = relMultiTableList_->item(r, 0);
        if (!item) continue;
        quesail::CatalogNode n = item->data(Qt::UserRole).value<quesail::CatalogNode>();
        if (n.object.isEmpty()) n.object = item->text().trimmed();
        nodes.push_back(n);
    }
    if (nodes.isEmpty())
        return;

    ++multiTableRequestSeq_;
    const quint64 seq = multiTableRequestSeq_;
    const quint64 connSeq = connectionRequestSeq_;
    sortingMultiTables_ = true;
    statusLabel_->setStatus(trText(QStringLiteral("正在读取外键结构并计算拓扑顺序…")), quesail::ui::StatusTone::Normal);
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    auto *worker = QThread::create([guard, profile, nodes, token, seq, connSeq]() {
        QVector<quesail::TableDefinition> defs;
        defs.reserve(nodes.size());
        QString error;
        try {
            QHash<QString, QVector<quesail::CatalogNode>> byScope; QHash<QString, quesail::ConnectionProfile> scopeProf; QHash<QString, QString> scopeSchema;
            for (const auto &node : nodes) {
                const auto scoped = quesail::scopeDatabase(profile, node); const QString sk = node.schema.isEmpty() ? scoped.database : node.schema; const QString key = scoped.database + QLatin1Char('|') + sk;
                byScope[key].push_back(node); if (!scopeProf.contains(key)) { scopeProf.insert(key, scoped); scopeSchema.insert(key, sk); }
            }
            for (auto it = byScope.cbegin(); it != byScope.cend(); ++it) {
                if (token && token->load()) break;
                auto db = quesail::connectDatabase(scopeProf.value(it.key()));
                const auto batch = quesail::er::readBatchTableDefinitions(*db, scopeProf.value(it.key()), scopeSchema.value(it.key()), it.value(), token);
                for (const auto &d : batch) defs.push_back(d);
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }

        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, defs, error, seq, connSeq]() {
            if (!guard || guard->multiTableRequestSeq_ != seq ||
                guard->connectionRequestSeq_ != connSeq || guard->currentProfileId() != profileId) {
                return;
            }
            guard->sortingMultiTables_ = false;
            guard->applyMultiTableSortResult(defs, error);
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

void DataGeneratorPane::applyMultiTableSortResult(const QVector<quesail::TableDefinition> &defs, const QString &error) {
    if (!error.isEmpty()) {
        statusLabel_->setError(quesail::trText(QStringLiteral("外键排序失败：%1")).arg(error));
        if (relMultiOrderHint_)
            relMultiOrderHint_->setText(quesail::trText(QStringLiteral("警告：读取外键结构失败（%1）")).arg(error));
        return;
    }
    if (defs.isEmpty())
        return;

    relCachedTableDefs_.clear();
    for (const auto &d : defs)
        relCachedTableDefs_.insert(multiTableNodeKey(d.node), d);

    const bool caseSensitive = quesail::isCaseSensitiveTableIdentifierDriver(currentDriver());
    const quesail::TableExportOrder exportOrder = quesail::orderTablesForSqlExport(defs, caseSensitive);
    const auto fkRel = quesail::ui::analyzeMultiTableFkRelations(defs, caseSensitive);
    const bool applyDefaultFkSelection = !multiTableSelectionTouched_;
    lastMultiTableHasCycles_ = exportOrder.hasCycles;
    lastMultiTableCycleTables_ = exportOrder.cycleTables;

    // Snapshot existing row check states and row counts
    struct RowSnapshot {
        Qt::CheckState checkState = Qt::Checked;
        QString rowCountText;
        bool customCount = false;
        QString displayLabel;
    };
    QHash<QString, RowSnapshot> snapshots;
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        const auto *item0 = relMultiTableList_->item(r, 0);
        const auto *item1 = relMultiTableList_->item(r, 1);
        if (!item0) continue;
        const auto node = item0->data(Qt::UserRole).value<quesail::CatalogNode>();
        const QString key = multiTableNodeKey(node);
        RowSnapshot snap;
        snap.checkState = item0->checkState();
        snap.displayLabel = item0->text();
        snap.rowCountText = item1 ? item1->text() : QString::number(defaultMultiTableRowCount());
        snap.customCount = item1 && item1->data(Qt::UserRole + 1).toBool();
        snapshots.insert(key, snap);
    }

    const quesail::CatalogNode scopeNode = scopeSelect_ ? scopeSelect_->currentData().value<quesail::CatalogNode>() : quesail::CatalogNode{};
    {
        const QSignalBlocker blocker(relMultiTableList_);
        relMultiTableList_->setRowCount(exportOrder.orderedIndices.size());

        for (int pos = 0; pos < exportOrder.orderedIndices.size(); ++pos) {
            const auto &def = defs.at(exportOrder.orderedIndices.at(pos));
            const QString key = multiTableNodeKey(def.node);
            const RowSnapshot snap = snapshots.value(key);

            QStringList fkDeps;
            for (const auto &obj : def.objects) {
                if (obj.kind != quesail::TableObjectKind::ForeignKey || !obj.enabled || obj.referenceTable.trimmed().isEmpty())
                    continue;
                const QString refName = obj.referenceTable.trimmed();
                if (!fkDeps.contains(refName, Qt::CaseSensitive))
                    fkDeps << refName;
            }

            const QString label = snap.displayLabel.isEmpty() ? relationalObjectLabel(def.node, scopeNode) : snap.displayLabel;
            const bool checkSingleTableFallback = fkRel.relatedKeys.isEmpty() && defs.size() == 1;
            const Qt::CheckState rowState = applyDefaultFkSelection ? ((fkRel.relatedKeys.contains(key) || checkSingleTableFallback) ? Qt::Checked : Qt::Unchecked) : snap.checkState;
            auto *nameItem = new QTableWidgetItem(label); nameItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            nameItem->setCheckState(rowState); nameItem->setData(Qt::UserRole, QVariant::fromValue(def.node)); relMultiTableList_->setItem(pos, 0, nameItem);

            auto *countItem = new QTableWidgetItem(snap.rowCountText.isEmpty() ? QString::number(defaultMultiTableRowCount()) : snap.rowCountText);
            countItem->setFlags(Qt::ItemIsEditable | Qt::ItemIsEnabled | Qt::ItemIsSelectable); countItem->setData(Qt::UserRole + 1, snap.customCount); relMultiTableList_->setItem(pos, 1, countItem);

            auto *orderItem = new QTableWidgetItem(QString::number(pos + 1)); orderItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable); relMultiTableList_->setItem(pos, 2, orderItem);

            QStringList fkParts;
            if (!fkDeps.isEmpty()) fkParts << quesail::trText(QStringLiteral("引用：%1")).arg(fkDeps.join(QStringLiteral(", ")));
            const QStringList revDeps = fkRel.referencedBy.value(key);
            if (!revDeps.isEmpty()) fkParts << quesail::trText(QStringLiteral("被引用：%1")).arg(revDeps.join(QStringLiteral(", ")));
            auto *fkItem = new QTableWidgetItem(fkParts.isEmpty() ? trText(QStringLiteral("无外键依赖")) : fkParts.join(QStringLiteral(" · ")));
            fkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable); relMultiTableList_->setItem(pos, 3, fkItem);
            auto *ruleStateItem = new QTableWidgetItem(multiTableRuleOverrides_.contains(key) ? trText(QStringLiteral("已自定义")) : trText(QStringLiteral("默认")));
            ruleStateItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable); relMultiTableList_->setItem(pos, 4, ruleStateItem);
        }
    }
    if (isMultiTableMode() && relMultiTableList_->rowCount() > 0) {
        int selectRow = 0;
        for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
            if (auto *it = relMultiTableList_->item(r, 0); it && it->checkState() == Qt::Checked) { selectRow = r; break; }
        }
        relMultiTableList_->selectRow(selectRow);
        onMultiTableRowSelectionChanged();
    }
    emitTabTitle();

    const QString statusSummary = refreshMultiTableDependencyHint();
    if (applyDefaultFkSelection && fkRel.relatedKeys.isEmpty() && defs.size() > 1 && relMultiOrderHint_)
        relMultiOrderHint_->setText(trText(QStringLiteral("当前范围内未检测到外键关联，可手动勾选目标表或点击“全选”。")));
    if (!statusSummary.isEmpty())
        statusLabel_->setStatus(statusSummary, quesail::ui::StatusTone::Normal);
}

QString DataGeneratorPane::refreshMultiTableDependencyHint() {
    if (!relMultiTableList_) return {};
    const auto res = quesail::ui::computeMultiTableDependencyHint(
        relMultiTableList_, relCachedTableDefs_,
        quesail::isCaseSensitiveTableIdentifierDriver(currentDriver()),
        lastMultiTableHasCycles_, lastMultiTableCycleTables_);
    if (relMultiOrderHint_) relMultiOrderHint_->setText(res.hintText);
    return res.statusSummary;
}

void DataGeneratorPane::startMultiTableGeneration(bool preview) {
    struct SelectedMultiTable {
        quesail::CatalogNode node;
        qint64 rowCount = 100;
    };
    QVector<SelectedMultiTable> selected;
    for (int r = 0; r < relMultiTableList_->rowCount(); ++r) {
        const auto *nameItem = relMultiTableList_->item(r, 0);
        if (!nameItem || nameItem->checkState() != Qt::Checked)
            continue;
        quesail::CatalogNode node = nameItem->data(Qt::UserRole).value<quesail::CatalogNode>();
        if (node.object.isEmpty())
            node.object = nameItem->text().trimmed();
        bool ok = false;
        const qint64 rows = relMultiTableList_->item(r, 1)
            ? relMultiTableList_->item(r, 1)->text().trimmed().toLongLong(&ok)
            : defaultMultiTableRowCount();
        selected.push_back({node, ok && rows > 0 ? qBound<qint64>(1, rows, quesail::maximumGenerationRows) : defaultMultiTableRowCount()});
    }
    if (selected.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("未选择目标表")),
                                            trText(QStringLiteral("请至少勾选一张需要生成数据的表。")));
        return;
    }

    const bool scriptOnly = preview || relOutputMode_->currentData().toString() == QLatin1String("script");
    const bool wantsDirect = !scriptOnly;
    const auto profOpt = resolveSelectedProfile(wantsDirect);
    if (!profOpt) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("无法执行批量生成")),
                                            trText(QStringLiteral("请先选择有效的关系型数据库连接。")));
        return;
    }
    const quesail::ConnectionProfile profile = *profOpt;
    if (wantsDirect && profile.readOnly) {
        quesail::ui::MessageDialog::warning(this, trText(QStringLiteral("只读连接")), trText(QStringLiteral("当前连接处于只读模式，可切换为“仅生成脚本”输出方式。")));
        return;
    }
    quesail::GenerationRequest turboReq; if (turboBar_) turboBar_->applyToRequest(turboReq);
    if (wantsDirect && turboBar_) { qint64 estTotal = 0; for (const auto &it : selected) estTotal += it.rowCount; if (!DataGeneratorTurboBar::confirmHighVolumeGeneration(this, estTotal, turboBar_->selectedEngineLabel(), turboReq.fastLoadSessionOptions)) return; }

    bool seedOk = false;
    const quint64 seed = qMax<quint64>(1, relSeedInput_->text().trimmed().toULongLong(&seedOk));
    Q_UNUSED(seedOk);
    if (multiTableRuleOverrides_.contains(editingMultiTableKey_)) saveActiveMultiTableRules();
    const auto ruleOverrides = multiTableRuleOverrides_;
    const QString polStr = relConflictPolicy_ ? relConflictPolicy_->currentData().toString() : QStringLiteral("retry");
    const auto conflictPolicy = polStr == QLatin1String("skip") ? quesail::GenerationConflictPolicy::Skip
        : polStr == QLatin1String("abort") ? quesail::GenerationConflictPolicy::AbortRollback
        : quesail::GenerationConflictPolicy::RegenerateRetry;
    const QString cmStr = relCommitMode_ ? relCommitMode_->currentData().toString() : QStringLiteral("batch_1000");
    const auto commitMode = cmStr == QLatin1String("single_tx") ? quesail::GenerationCommitMode::SingleTransaction : quesail::GenerationCommitMode::BatchCommit;

    if (cancel_) cancel_->store(true);
    cancel_ = quesail::cancellation();
    ++multiTableRequestSeq_;
    const quint64 seq = multiTableRequestSeq_;
    const quint64 connSeq = connectionRequestSeq_;
    running_ = true;
    progressBar_->setVisible(true);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    statusLabel_->setStatus(preview ? trText(QStringLiteral("正在生成多表关联预览…")) : trText(QStringLiteral("正在执行多表关联批量生成…")), quesail::ui::StatusTone::Normal);
    updateActionStates();

    QPointer<DataGeneratorPane> guard(this);
    const auto token = cancel_;
    const auto tracked = preview ? std::shared_ptr<quesail::ui::TrackedExternalTask>{}
        : quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("批量生成测试数据"), quesail::trText(QStringLiteral("%1 · %2 张表")).arg(profile.name).arg(selected.size())), token);
    auto *worker = QThread::create([guard, profile, selected, preview, scriptOnly, seed, ruleOverrides, conflictPolicy, commitMode, turboReq, token, seq, connSeq, tracked]() {
        QString error;
        quesail::CatalogNode failedNode;
        std::optional<quesail::TableDefinition> failedDef;
        bool cancelled = false;
        bool hasCycles = false;
        QStringList cycleTables;
        QStringList orderedNames;
        QString combinedScript;
        qint64 totalWrittenRows = 0;
        int completedTables = 0;
        constexpr int maxCombinedBytes = 2 * 1024 * 1024;
        bool scriptTruncated = false;

        try {
            QVector<quesail::TableDefinition> defs;
            defs.reserve(selected.size());
            QHash<QString, QVector<quesail::CatalogNode>> byScope; QHash<QString, quesail::ConnectionProfile> scopeProf; QHash<QString, QString> scopeSchema;
            for (const auto &item : selected) {
                const auto scoped = quesail::scopeDatabase(profile, item.node); const QString sk = item.node.schema.isEmpty() ? scoped.database : item.node.schema; const QString key = scoped.database + QLatin1Char('|') + sk;
                byScope[key].push_back(item.node); if (!scopeProf.contains(key)) { scopeProf.insert(key, scoped); scopeSchema.insert(key, sk); }
            }
            for (auto it = byScope.cbegin(); it != byScope.cend(); ++it) {
                if (token && token->load()) { cancelled = true; break; }
                auto metaDb = quesail::connectDatabase(scopeProf.value(it.key()));
                const auto batch = quesail::er::readBatchTableDefinitions(*metaDb, scopeProf.value(it.key()), scopeSchema.value(it.key()), it.value(), token);
                for (const auto &d : batch) defs.push_back(d);
            }

            if (!cancelled) {
                const bool caseSensitive = quesail::isCaseSensitiveTableIdentifierDriver(profile.driver);
                orderedNames = quesail::orderTablesForDataGeneration(defs, caseSensitive);
                const quesail::TableExportOrder exportOrder = quesail::orderTablesForSqlExport(defs, caseSensitive);
                hasCycles = exportOrder.hasCycles;
                cycleTables = exportOrder.cycleTables;
                const int totalTables = exportOrder.orderedIndices.size();

                for (int step = 0; step < totalTables; ++step) {
                    if (token && token->load()) {
                        cancelled = true;
                        break;
                    }
                    const int idx = exportOrder.orderedIndices.at(step);
                    const auto &def = defs.at(idx);
                    const qint64 rowTarget = preview
                        ? qMin<qint64>(selected.at(idx).rowCount, 5)
                        : selected.at(idx).rowCount;
                    const auto scoped = quesail::scopeDatabase(profile, def.node);
                    const QString tableName = def.node.object;

                    if (tracked) tracked->reportProgress({step, totalTables, quesail::TaskUnit::Items, tableName});
                    QMetaObject::invokeMethod(qApp, [guard, seq, connSeq, step, totalTables, tableName]() {
                        if (!guard || !guard->running_ || guard->multiTableRequestSeq_ != seq || guard->connectionRequestSeq_ != connSeq) return;
                        guard->progressBar_->setValue(totalTables > 0 ? (step * 100) / totalTables : 0);
                        guard->statusLabel_->setStatus(quesail::trText(QStringLiteral("正在批量生成 (%1/%2)：%3")).arg(step + 1).arg(totalTables).arg(tableName), quesail::ui::StatusTone::Normal);
                    }, Qt::QueuedConnection);

                    quesail::TableTask task;
                    task.action = quesail::TableAction::GenerateData;
                    task.node = def.node;
                    task.generation.sizeMode = quesail::GenerationSizeMode::Rows;
                    task.generation.size = QString::number(rowTarget);
                    task.maxRows = int(qBound<qint64>(1, rowTarget, quesail::maximumGenerationRows));
                    task.generation.seed = seed + quint64(step);
                    task.generation.preview = scriptOnly;
                    task.generation.conflictPolicy = conflictPolicy;
                    task.generation.commitMode = commitMode;
                    task.generation.engineMode = turboReq.engineMode; task.generation.parallelWorkers = turboReq.parallelWorkers; task.generation.fastLoadSessionOptions = turboReq.fastLoadSessionOptions;
                    task.generation.batchCommitRows = 1000;
                    const QString tableKey = multiTableNodeKey(def.node);
                    task.generationRules = ruleOverrides.contains(tableKey)
                        ? ruleOverrides.value(tableKey)
                        : quesail::suggestedGenerationRules(def, scoped.driver);

                    const auto outcome = quesail::runTableTask(
                        scoped, task, token, {},
                        [guard, seq, connSeq, step, totalTables, tableName](const quesail::TaskProgress &progress) {
                            const qint64 done = progress.done;
                            const qint64 total = progress.total;
                            QMetaObject::invokeMethod(qApp, [guard, seq, connSeq, step, totalTables, tableName, done, total]() {
                                if (!guard || !guard->running_ || guard->multiTableRequestSeq_ != seq || guard->connectionRequestSeq_ != connSeq)
                                    return;
                                if (total > 0 && totalTables > 0) {
                                    const double frac = std::clamp(double(done) / double(total), 0.0, 1.0);
                                    const int pct = int(((double(step) + frac) / double(totalTables)) * 100.0);
                                    guard->progressBar_->setValue(qBound(0, pct, 100));
                                    guard->statusLabel_->setStatus(
                                        quesail::trText(QStringLiteral("正在生成 (%1/%2) %3：%4 / %5 行"))
                                            .arg(step + 1)
                                            .arg(totalTables)
                                            .arg(tableName, QLocale().toString(done), QLocale().toString(total)), quesail::ui::StatusTone::Normal);
                                }
                            }, Qt::QueuedConnection);
                        });

                    if (outcome.cancelled || (token && token->load())) {
                        cancelled = true;
                        break;
                    }
                    if (!outcome.error.isEmpty()) {
                        error = quesail::trText(QStringLiteral("表 %1 生成失败：%2")).arg(def.node.object, outcome.error);
                        failedNode = def.node;
                        failedDef = def;
                        break;
                    }

                    ++completedTables;
                    const qint64 rowsCount = scriptOnly ? outcome.result.rows.size() : outcome.rows;
                    totalWrittenRows += rowsCount;

                    QString section;
                    if (scriptOnly) {
                        const QString sql = (!outcome.result.columns.isEmpty() && !outcome.result.rows.isEmpty())
                            ? formatGenerationPreviewSql(scoped.driver, def.node, def, outcome.result, preview ? 5 : 128)
                            : QString{};
                        section = quesail::trText(QStringLiteral("-- [%1/%2] %3（%4 行）\n%5"))
                            .arg(step + 1)
                            .arg(totalTables)
                            .arg(def.node.object)
                            .arg(rowsCount)
                            .arg(sql);
                    } else {
                        section = quesail::ui::formatMultiTableExecutionLine(
                            step + 1, totalTables, def.node.object, rowsCount,
                            outcome.conflictRetries, outcome.skippedRows);
                    }
                    if (!scriptTruncated) {
                        if (combinedScript.toUtf8().size() + section.toUtf8().size() <= maxCombinedBytes) {
                            if (!combinedScript.isEmpty())
                                combinedScript += QStringLiteral("\n\n");
                            combinedScript += section;
                        } else {
                            scriptTruncated = true;
                            combinedScript += QStringLiteral("\n\n") +
                                trText(QStringLiteral("-- 输出预览已达到 2 MiB 上限，其余内容已省略"));
                        }
                    }
                }
            }
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }

        const int totalSelected = selected.size();
        if (tracked) tracked->finish({quesail::trText(QStringLiteral("已完成 %1 / %2 张表，共 %3 行")).arg(completedTables).arg(totalSelected).arg(totalWrittenRows), error, {}, {}, cancelled, {}});
        QMetaObject::invokeMethod(qApp, [guard, profileId = profile.id, error, failedNode, failedDef, cancelled, hasCycles, cycleTables,
                                         orderedNames, combinedScript, totalWrittenRows, completedTables,
                                         totalSelected, preview, scriptOnly, seq, connSeq]() {
            if (!guard || guard->multiTableRequestSeq_ != seq || guard->connectionRequestSeq_ != connSeq)
                return;
            guard->running_ = false;
            guard->progressBar_->setVisible(false);

            if (cancelled) {
                guard->statusLabel_->setWarning(
                    quesail::trText(QStringLiteral("已停止多表批量生成（已完成 %1 / %2 张表）。"))
                        .arg(completedTables)
                        .arg(totalSelected));
                guard->updateActionStates();
                return;
            }
            if (!error.isEmpty()) {
                guard->statusLabel_->setError(error);
                guard->showGenerationErrorDialog(
                    quesail::trText(QStringLiteral("多表数据生成失败")),
                    error,
                    profileId,
                    failedNode,
                    failedDef);
                guard->updateActionStates();
                return;
            }

            if (!combinedScript.isEmpty()) {
                guard->fullGeneratedScript_ = combinedScript;
                guard->previewEditor_->setPlainText(combinedScript);
            }
            if (guard->relMultiOrderHint_ && !orderedNames.isEmpty()) {
                QString hint = quesail::trText(QStringLiteral("拓扑执行顺序：%1")).arg(orderedNames.join(QStringLiteral(" -> ")));
                if (hasCycles) {
                    hint += QStringLiteral("\n") +
                        quesail::trText(QStringLiteral("警告：检测到外键循环依赖（%1）。")).arg(cycleTables.join(QStringLiteral(", ")));
                }
                guard->relMultiOrderHint_->setText(hint);
            }
            if (scriptOnly) {
                guard->statusLabel_->setSuccess(preview
                    ? quesail::trText(QStringLiteral("已生成 %1 张表的拓扑序预览（顺序：%2）。"))
                          .arg(completedTables)
                          .arg(orderedNames.join(QStringLiteral(" -> ")))
                    : quesail::trText(QStringLiteral("已生成 %1 张表的拓扑序 INSERT 脚本（顺序：%2）。"))
                          .arg(completedTables)
                          .arg(orderedNames.join(QStringLiteral(" -> "))));
            } else {
                guard->statusLabel_->setSuccess(
                    quesail::trText(QStringLiteral("已完成多表批量生成：%1 张表，共写入 %2 行（顺序：%3）。"))
                        .arg(completedTables)
                        .arg(QLocale().toString(totalWrittenRows))
                        .arg(orderedNames.join(QStringLiteral(" -> "))));
                if (completedTables > 0 && guard->onMutated_)
                    guard->onMutated_(profileId);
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
