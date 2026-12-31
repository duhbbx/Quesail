// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "pii_compliance_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "scope_cascade_controller.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractTableModel>
#include <QBrush>
#include <QColor>
#include <QEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThreadPool>
#include <QVBoxLayout>

#include <memory>
#include <utility>

namespace {

constexpr int kFilterAll = -1;

QColor riskLevelColor(quesail::ComplianceRiskLevel risk, const quesail::ThemeColorTokens &c) {
    switch (risk) {
    case quesail::ComplianceRiskLevel::Critical: return QColor(c.danger);
    case quesail::ComplianceRiskLevel::High: return QColor(c.badgeStagingFg);
    case quesail::ComplianceRiskLevel::Medium: return QColor(c.warning);
    case quesail::ComplianceRiskLevel::Low: return QColor(c.accent);
    }
    return QColor(c.textPrimary);
}

bool writeUtf8ReportFile(QWidget *parent,
                         const QString &filePath,
                         const QString &content,
                         const QString &successTitle) {
    QSaveFile file(filePath);
    const QByteArray bytes = content.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            parent,
            quesail::trText(QStringLiteral("导出失败")),
            quesail::trText(QStringLiteral("无法写入报告文件：%1")).arg(file.errorString()));
        return false;
    }
    quesail::ui::MessageDialog::information(
        parent,
        successTitle,
        quesail::trText(QStringLiteral("已导出脱敏合规报告至：%1")).arg(filePath));
    return true;
}

} // namespace

class PiiCompliancePane::FindingsTableModel final : public QAbstractTableModel {
public:
    explicit FindingsTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setFindings(const QVector<quesail::ComplianceFinding> &findings) {
        beginResetModel();
        findings_ = findings;
        checked_.fill(true, int(findings_.size()));
        rebuildFilterLocked();
        endResetModel();
    }

    void setRiskFilter(int filterValue) {
        if (riskFilter_ == filterValue)
            return;
        beginResetModel();
        riskFilter_ = filterValue;
        rebuildFilterLocked();
        endResetModel();
    }

    QVector<quesail::ComplianceFinding> checkedFindings() const {
        QVector<quesail::ComplianceFinding> out;
        for (int i = 0; i < int(findings_.size()); ++i) {
            if (i < int(checked_.size()) && checked_.at(i))
                out.push_back(findings_.at(i));
        }
        return out;
    }

    void refreshTheme() {
        if (!visibleIndices_.isEmpty())
            emit dataChanged(index(0, 0), index(int(visibleIndices_.size()) - 1, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : int(visibleIndices_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 7;
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        Qt::ItemFlags base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("选择"));
        case 1: return quesail::trText(QStringLiteral("风险"));
        case 2: return quesail::trText(QStringLiteral("类型"));
        case 3: return quesail::trText(QStringLiteral("表名"));
        case 4: return quesail::trText(QStringLiteral("字段"));
        case 5: return quesail::trText(QStringLiteral("命中/抽样"));
        case 6: return quesail::trText(QStringLiteral("脱敏样本"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(visibleIndices_.size()))
            return {};
        const int srcIdx = visibleIndices_.at(index.row());
        const quesail::ComplianceFinding &f = findings_.at(srcIdx);

        if (role == Qt::CheckStateRole && index.column() == 0)
            return checked_.at(srcIdx) ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return {};
            case 1: return quesail::complianceRiskLevelLabel(f.risk);
            case 2: return quesail::complianceFindingKindLabel(f.kind);
            case 3:
                return f.schema.isEmpty() ? f.table
                                          : (f.schema + QLatin1Char('.') + f.table);
            case 4: return f.column;
            case 5:
                return QStringLiteral("%1/%2 (%3%)")
                    .arg(f.matchedRows)
                    .arg(f.sampledRows)
                    .arg(QString::number(f.hitRate * 100.0, 'f', 1));
            case 6: return f.maskedSamples.join(QStringLiteral(", "));
            default: return {};
            }
        }

        if (role == Qt::ForegroundRole && index.column() == 1) {
            const auto &c = quesail::activeThemeSpec().colors;
            return QBrush(riskLevelColor(f.risk, c));
        }

        if (role == Qt::ToolTipRole && index.column() == 6)
            return f.maskedSamples.join(QLatin1Char('\n'));

        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(visibleIndices_.size()))
            return false;
        if (role == Qt::CheckStateRole && index.column() == 0) {
            const int srcIdx = visibleIndices_.at(index.row());
            checked_[srcIdx] = (value.toInt() == Qt::Checked);
            emit dataChanged(index, index, {Qt::CheckStateRole});
            return true;
        }
        return false;
    }

private:
    void rebuildFilterLocked() {
        visibleIndices_.clear();
        for (int i = 0; i < int(findings_.size()); ++i) {
            if (riskFilter_ == kFilterAll || static_cast<int>(findings_.at(i).risk) == riskFilter_)
                visibleIndices_.push_back(i);
        }
    }

    QVector<quesail::ComplianceFinding> findings_;
    QVector<bool> checked_;
    QVector<int> visibleIndices_;
    int riskFilter_ = kFilterAll;
};

PiiCompliancePane::PiiCompliancePane(const QVector<quesail::ConnectionProfile> &profiles,
                                     const QString &initialProfileId,
                                     const QString &initialDatabase,
                                     const QString &initialSchema,
                                     QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      initialSchema_(initialSchema) {
    profileId = initialProfileId;
    database = initialDatabase;
    setObjectName(QStringLiteral("piiCompliancePane"));
    buildUi(initialProfileId, initialDatabase, initialSchema);
    applyThemeStyling();
    updateKpiCards();
    updateActionStates();

    quesail::ui::bindThemeRefresh(this, [this]() {
        applyThemeStyling();
    });
}

PiiCompliancePane::~PiiCompliancePane() {
    if (scanCancel_)
        scanCancel_->store(true);
}

QJsonObject PiiCompliancePane::sessionState() const {
    const quesail::ComplianceScanOptions opts = collectScanOptions();
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("pii_compliance")},
        {QStringLiteral("profileId"), connSelect_ ? connSelect_->currentData().toString() : profileId},
        {QStringLiteral("database"), dbInput_ ? dbInput_->currentText().trimmed() : database},
        {QStringLiteral("schema"), schemaInput_ ? schemaInput_->currentText().trimmed() : initialSchema_},
        {QStringLiteral("sampleRowsPerTable"), opts.sampleRowsPerTable},
        {QStringLiteral("maxTables"), opts.maxTables},
        {QStringLiteral("scanPii"), opts.scanPii},
        {QStringLiteral("scanSecrets"), opts.scanSecrets},
        {QStringLiteral("ignorePlaceholderEmails"), opts.ignorePlaceholderEmails},
        {QStringLiteral("ignorePasswordHashes"), opts.ignorePasswordHashes},
        {QStringLiteral("customRegex"), opts.customRegex},
    };
}

void PiiCompliancePane::setBusy(bool busy) {
    externalBusy_ = busy;
    if (scopeCascade_)
        scopeCascade_->setLocked(busy);
    updateActionStates();
}

void PiiCompliancePane::setCachedNamespacesProvider(
    std::function<QVector<quesail::CatalogNode>(const QString &)> fn) {
    cachedNamespaces_ = std::move(fn);
    if (scopeCascade_)
        scopeCascade_->onConnectionChanged({}, {}, {}, true);
}

void PiiCompliancePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemeStyling();
}

QFrame *PiiCompliancePane::buildKpiCard(const QString &titleText,
                                        QLabel **valueLabelOut,
                                        QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setFrameShape(QFrame::StyledPanel);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 8, 12, 8);
    layout->setSpacing(2);

    auto *titleLabel = new QLabel(titleText, card);
    titleLabel->setProperty("kpiTitle", true);
    quesail::ui::applyRelativeFont(titleLabel, -1, false);

    auto *valueLabel = new QLabel(QStringLiteral("-"), card);
    valueLabel->setProperty("kpiValue", true);
    quesail::ui::applyRelativeFont(valueLabel, 4, true);

    layout->addWidget(titleLabel);
    layout->addWidget(valueLabel);
    if (valueLabelOut)
        *valueLabelOut = valueLabel;
    return card;
}

void PiiCompliancePane::buildUi(const QString &initialProfileId,
                                const QString &initialDatabase,
                                const QString &initialSchema) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // Top configuration card
    configCard_ = new QFrame(this);
    configCard_->setObjectName(QStringLiteral("piiComplianceConfigCard"));
    auto *configLayout = new QVBoxLayout(configCard_);
    configLayout->setContentsMargins(12, 10, 12, 10);
    configLayout->setSpacing(8);

    auto *row1 = new QHBoxLayout();
    row1->setSpacing(8);

    auto *connLabel = new QLabel(quesail::trText(QStringLiteral("连接")), configCard_);
    connSelect_ = new quesail::ui::Select(configCard_);
    connSelect_->setObjectName(QStringLiteral("piiComplianceConnSelect"));
    connSelect_->setMinimumWidth(180);
    populateConnections(initialProfileId);

    auto *dbLabel = new QLabel(quesail::trText(QStringLiteral("数据库")), configCard_);
    dbInput_ = new quesail::ui::Select(configCard_);
    dbInput_->setObjectName(QStringLiteral("piiComplianceDbInput"));
    dbInput_->setEditable(true);
    dbInput_->enableTextFilter();
    dbInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = dbInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("可选，留空用默认")));
        le->setClearButtonEnabled(true);
        le->setText(initialDatabase);
    }
    dbInput_->setMinimumWidth(140);
    dbInput_->setMaximumWidth(180);

    auto *schemaLabel = new QLabel(quesail::trText(QStringLiteral("模式")), configCard_);
    schemaInput_ = new quesail::ui::Select(configCard_);
    schemaInput_->setObjectName(QStringLiteral("piiComplianceSchemaInput"));
    schemaInput_->setEditable(true);
    schemaInput_->enableTextFilter();
    schemaInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = schemaInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("可选 Schema")));
        le->setClearButtonEnabled(true);
        le->setText(initialSchema);
    }
    schemaInput_->setMinimumWidth(130);
    schemaInput_->setMaximumWidth(170);

    auto *sampleLabel = new QLabel(quesail::trText(QStringLiteral("每表抽样")), configCard_);
    sampleRowsSpin_ = new quesail::ui::NumberInput(configCard_);
    sampleRowsSpin_->setRange(1, 5000);
    sampleRowsSpin_->setValue(100);
    sampleRowsSpin_->setMaximumWidth(80);

    auto *maxTablesLabel = new QLabel(quesail::trText(QStringLiteral("最大表数")), configCard_);
    maxTablesSpin_ = new quesail::ui::NumberInput(configCard_);
    maxTablesSpin_->setRange(1, 1000);
    maxTablesSpin_->setValue(200);
    maxTablesSpin_->setMaximumWidth(80);

    row1->addWidget(connLabel);
    row1->addWidget(connSelect_);
    row1->addWidget(dbLabel);
    row1->addWidget(dbInput_);
    row1->addWidget(schemaLabel);
    row1->addWidget(schemaInput_);
    row1->addWidget(sampleLabel);
    row1->addWidget(sampleRowsSpin_);
    row1->addWidget(maxTablesLabel);
    row1->addWidget(maxTablesSpin_);
    row1->addStretch(1);

    auto *row2 = new QHBoxLayout();
    row2->setSpacing(10);

    scanPiiCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("个人隐私 PII")), configCard_);
    scanPiiCheck_->setChecked(true);
    scanSecretsCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("密钥与令牌")), configCard_);
    scanSecretsCheck_->setChecked(true);
    ignorePlaceholderEmailsCheck_ =
        new quesail::ui::CheckBox(quesail::trText(QStringLiteral("忽略测试占位邮箱")), configCard_);
    ignorePlaceholderEmailsCheck_->setChecked(true);
    ignorePasswordHashesCheck_ =
        new quesail::ui::CheckBox(quesail::trText(QStringLiteral("忽略哈希密码")), configCard_);
    ignorePasswordHashesCheck_->setChecked(true);

    auto *regexLabel = new QLabel(quesail::trText(QStringLiteral("自定义正则")), configCard_);
    customRegexInput_ = new quesail::ui::TextInput(configCard_);
    customRegexInput_->setObjectName(QStringLiteral("piiComplianceCustomRegexInput"));
    customRegexInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选正则规则")));
    customRegexInput_->setMinimumWidth(140);

    row2->addWidget(scanPiiCheck_);
    row2->addWidget(scanSecretsCheck_);
    row2->addWidget(ignorePlaceholderEmailsCheck_);
    row2->addWidget(ignorePasswordHashesCheck_);
    row2->addWidget(regexLabel);
    row2->addWidget(customRegexInput_, 1);

    auto *row3 = new QHBoxLayout();
    row3->setSpacing(8);

    startScanBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始排雷扫描")), configCard_);
    startScanBtn_->setObjectName(QStringLiteral("piiComplianceStartBtn"));
    startScanBtn_->setProperty("primary", true);

    cancelScanBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消")),
                                             QStringLiteral("piiComplianceCancelBtn"),
                                             configCard_);
    exportMdBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出 Markdown")),
                                           QStringLiteral("piiComplianceExportMdBtn"),
                                           configCard_);
    exportJsonBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出 JSON")),
                                             QStringLiteral("piiComplianceExportJsonBtn"),
                                             configCard_);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪：选择目标连接并执行只读抽样扫描")), configCard_);
    statusLabel_->setObjectName(QStringLiteral("piiComplianceStatusLabel"));

    row3->addWidget(startScanBtn_);
    row3->addWidget(cancelScanBtn_);
    row3->addWidget(exportMdBtn_);
    row3->addWidget(exportJsonBtn_);
    row3->addSpacing(8);
    row3->addWidget(statusLabel_, 1);

    configLayout->addLayout(row1);
    configLayout->addLayout(row2);
    configLayout->addLayout(row3);
    root->addWidget(configCard_);

    // 4 KPI summary cards
    auto *kpiLayout = new QGridLayout();
    kpiLayout->setSpacing(8);
    kpiOverallCard_ = buildKpiCard(quesail::trText(QStringLiteral("总体风险评级")), &kpiOverallValue_, this);
    kpiTablesCard_ = buildKpiCard(quesail::trText(QStringLiteral("已扫描表数")), &kpiTablesValue_, this);
    kpiColumnsCard_ = buildKpiCard(quesail::trText(QStringLiteral("命中风险列数")), &kpiColumnsValue_, this);
    kpiCriticalCard_ = buildKpiCard(quesail::trText(QStringLiteral("严重与高危凭据")), &kpiCriticalValue_, this);
    kpiLayout->addWidget(kpiOverallCard_, 0, 0);
    kpiLayout->addWidget(kpiTablesCard_, 0, 1);
    kpiLayout->addWidget(kpiColumnsCard_, 0, 2);
    kpiLayout->addWidget(kpiCriticalCard_, 0, 3);
    root->addLayout(kpiLayout);

    // Main splitter: findings table on top, SQL preview on bottom
    auto *splitter = new QSplitter(Qt::Vertical, this);

    auto *tableContainer = new QWidget(splitter);
    auto *tableLayout = new QVBoxLayout(tableContainer);
    tableLayout->setContentsMargins(0, 0, 0, 0);
    tableLayout->setSpacing(6);

    auto *filterBar = new QHBoxLayout();
    filterBar->setSpacing(8);
    auto *filterLabel = new QLabel(quesail::trText(QStringLiteral("风险筛选")), tableContainer);
    riskFilterSelect_ = new quesail::ui::Select(tableContainer);
    riskFilterSelect_->setObjectName(QStringLiteral("piiComplianceRiskFilterSelect"));
    riskFilterSelect_->addItem(quesail::trText(QStringLiteral("全部风险")), kFilterAll);
    riskFilterSelect_->addItem(quesail::complianceRiskLevelLabel(quesail::ComplianceRiskLevel::Critical),
                               static_cast<int>(quesail::ComplianceRiskLevel::Critical));
    riskFilterSelect_->addItem(quesail::complianceRiskLevelLabel(quesail::ComplianceRiskLevel::High),
                               static_cast<int>(quesail::ComplianceRiskLevel::High));
    riskFilterSelect_->addItem(quesail::complianceRiskLevelLabel(quesail::ComplianceRiskLevel::Medium),
                               static_cast<int>(quesail::ComplianceRiskLevel::Medium));
    riskFilterSelect_->addItem(quesail::complianceRiskLevelLabel(quesail::ComplianceRiskLevel::Low),
                               static_cast<int>(quesail::ComplianceRiskLevel::Low));
    filterBar->addWidget(filterLabel);
    filterBar->addWidget(riskFilterSelect_);
    filterBar->addStretch(1);
    tableLayout->addLayout(filterBar);

    findingsModel_ = new FindingsTableModel(this);
    findingsTable_ = new quesail::ui::ObjectGrid(tableContainer);
    findingsTable_->setObjectName(QStringLiteral("piiComplianceFindingsTable"));
    findingsTable_->setModel(findingsModel_);
    findingsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    findingsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    findingsTable_->setAlternatingRowColors(true);
    findingsTable_->verticalHeader()->setVisible(false);
    auto *header = findingsTable_->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(6, QHeaderView::Stretch);
    tableLayout->addWidget(findingsTable_, 1);

    auto *sqlContainer = new QWidget(splitter);
    auto *sqlLayout = new QVBoxLayout(sqlContainer);
    sqlLayout->setContentsMargins(0, 0, 0, 0);
    sqlLayout->setSpacing(6);

    auto *sqlHeader = new QHBoxLayout();
    sqlHeader->setSpacing(8);
    auto *sqlTitle = new QLabel(quesail::trText(QStringLiteral("原地脱敏 SQL 预览（已勾选风险项，事务包裹）")), sqlContainer);
    openSqlBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("在编辑器打开脱敏 SQL")), sqlContainer);
    openSqlBtn_->setObjectName(QStringLiteral("piiComplianceOpenSqlBtn"));
    sqlHeader->addWidget(sqlTitle);
    sqlHeader->addStretch(1);
    sqlHeader->addWidget(openSqlBtn_);
    sqlLayout->addLayout(sqlHeader);

    sqlPreviewEdit_ = new QPlainTextEdit(sqlContainer);
    sqlPreviewEdit_->setObjectName(QStringLiteral("piiComplianceSqlPreview"));
    sqlPreviewEdit_->setReadOnly(true);
    sqlPreviewEdit_->setProperty("sqlTextViewport", true);
    sqlPreviewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreviewEdit_->setPlaceholderText(quesail::trText(QStringLiteral("扫描命中风险列后，此处自动生成方言事务化原地脱敏 SQL")));
    sqlLayout->addWidget(sqlPreviewEdit_, 1);

    splitter->addWidget(tableContainer);
    splitter->addWidget(sqlContainer);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    // Wire signals
    connect(startScanBtn_, &QPushButton::clicked, this, &PiiCompliancePane::startScan);
    connect(cancelScanBtn_, &QToolButton::clicked, this, &PiiCompliancePane::cancelScan);
    connect(exportMdBtn_, &QToolButton::clicked, this, &PiiCompliancePane::exportMarkdown);
    connect(exportJsonBtn_, &QToolButton::clicked, this, &PiiCompliancePane::exportJson);
    connect(openSqlBtn_, &QPushButton::clicked, this, &PiiCompliancePane::openSelectedSqlInEditor);
    connect(riskFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onRiskFilterChanged(); });
    connect(findingsModel_, &QAbstractItemModel::dataChanged,
            this, [this](const QModelIndex &, const QModelIndex &, const QVector<int> &) {
                updateSqlPreview();
                updateActionStates();
            });
    quesail::ui::ScopeCascadeBindings bindings;
    bindings.connection = connSelect_;
    bindings.database = dbInput_;
    bindings.databaseLabel = dbLabel;
    bindings.schema = schemaInput_;
    bindings.schemaLabel = schemaLabel;
    bindings.allDatabasesLabel = quesail::trText(QStringLiteral("可选，留空用默认"));
    bindings.allSchemasLabel = quesail::trText(QStringLiteral("可选 Schema"));
    bindings.profileLookup = [this](const QString &pid) -> std::optional<quesail::ConnectionProfile> {
        for (int i = 0; i < int(profiles_.size()); ++i) {
            if (profiles_.at(i).id == pid)
                return profiles_.at(i);
        }
        return std::nullopt;
    };
    bindings.cachedNamespaces = [this](const QString &pid) {
        return cachedNamespaces_ ? cachedNamespaces_(pid) : QVector<quesail::CatalogNode>{};
    };
    bindings.onScopeChanged = [this] {
        if (const quesail::ConnectionProfile *p = selectedProfile())
            profileId = p->id;
        updateSqlPreview();
        updateActionStates();
    };
    scopeCascade_ = new quesail::ui::ScopeCascadeController(std::move(bindings), this);
}

void PiiCompliancePane::populateConnections(const QString &initialProfileId) {
    if (!connSelect_)
        return;
    const QSignalBlocker blocker(connSelect_);
    connSelect_->clear();
    int selectedIdx = -1;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const quesail::ConnectionProfile &p = profiles_.at(i);
        const QString label = QStringLiteral("%1 (%2)")
                                  .arg(p.name.isEmpty() ? p.id : p.name,
                                       quesail::databaseKindName(p.driver));
        connSelect_->addItem(label, p.id);
        if (!initialProfileId.isEmpty() && p.id == initialProfileId)
            selectedIdx = i;
    }
    if (selectedIdx >= 0)
        connSelect_->setCurrentIndex(selectedIdx);
}

void PiiCompliancePane::applyThemeStyling() {
    quesail::ui::styleCardPanel(configCard_);
    quesail::ui::styleCardPanel(kpiOverallCard_);
    quesail::ui::styleCardPanel(kpiTablesCard_);
    quesail::ui::styleCardPanel(kpiColumnsCard_);
    quesail::ui::styleCardPanel(kpiCriticalCard_);

    const auto &c = quesail::activeThemeSpec().colors;
    const auto &ed = quesail::activeThemeSpec().editor;

    if (sqlPreviewEdit_) {
        sqlPreviewEdit_->setStyleSheet(
            QStringLiteral("QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:3px; }")
                .arg(ed.background, ed.foreground, c.border));
    }

    if (statusLabel_) {
        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(c.textSecondary));
    }

    if (findingsModel_)
        findingsModel_->refreshTheme();

    updateKpiCards();
}

void PiiCompliancePane::updateKpiCards() {
    const auto &c = quesail::activeThemeSpec().colors;
    const bool hasReport = !currentReport_.generatedAtIso.isEmpty();

    QString overallText = quesail::trText(QStringLiteral("未扫描"));
    QString overallColor = c.textMuted;
    if (hasReport) {
        if (currentReport_.criticalCount > 0) {
            overallText = quesail::trText(QStringLiteral("严重"));
            overallColor = c.danger;
        } else if (currentReport_.highCount > 0) {
            overallText = quesail::trText(QStringLiteral("高危"));
            overallColor = c.badgeStagingFg;
        } else if (currentReport_.mediumCount > 0) {
            overallText = quesail::trText(QStringLiteral("中危"));
            overallColor = c.warning;
        } else if (currentReport_.lowCount > 0) {
            overallText = quesail::trText(QStringLiteral("低危"));
            overallColor = c.accent;
        } else if (currentReport_.error.isEmpty()) {
            overallText = quesail::trText(QStringLiteral("安全"));
            overallColor = c.success;
        } else {
            overallText = quesail::trText(QStringLiteral("失败"));
            overallColor = c.danger;
        }
    }

    if (kpiOverallValue_) {
        kpiOverallValue_->setText(overallText);
        kpiOverallValue_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(overallColor));
    }
    if (kpiTablesValue_) {
        kpiTablesValue_->setText(hasReport ? QString::number(currentReport_.tablesScanned) : QStringLiteral("-"));
        kpiTablesValue_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(c.textPrimary));
    }
    if (kpiColumnsValue_) {
        kpiColumnsValue_->setText(hasReport ? QString::number(int(currentReport_.findings.size())) : QStringLiteral("-"));
        kpiColumnsValue_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(c.textPrimary));
    }
    if (kpiCriticalValue_) {
        const int critHigh = currentReport_.criticalCount + currentReport_.highCount;
        kpiCriticalValue_->setText(hasReport ? QString::number(critHigh) : QStringLiteral("-"));
        kpiCriticalValue_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; }").arg(critHigh > 0 ? c.danger : c.textPrimary));
    }
}

void PiiCompliancePane::updateSqlPreview() {
    if (!sqlPreviewEdit_ || !findingsModel_)
        return;
    const QVector<quesail::ComplianceFinding> checked = findingsModel_->checkedFindings();
    if (checked.isEmpty()) {
        sqlPreviewEdit_->clear();
        return;
    }
    const QString sql = quesail::buildBatchInPlaceMaskingSql(activeDriverKind(), checked);
    sqlPreviewEdit_->setPlainText(sql);
}

void PiiCompliancePane::updateActionStates() {
    const bool hasConn = (selectedProfile() != nullptr);
    const bool hasReport = !currentReport_.generatedAtIso.isEmpty();
    const bool hasCheckedSql = sqlPreviewEdit_ && !sqlPreviewEdit_->toPlainText().trimmed().isEmpty();

    if (startScanBtn_)
        startScanBtn_->setEnabled(hasConn && !scanning_ && !externalBusy_);
    if (cancelScanBtn_)
        cancelScanBtn_->setEnabled(scanning_);
    if (exportMdBtn_)
        exportMdBtn_->setEnabled(hasReport && !scanning_);
    if (exportJsonBtn_)
        exportJsonBtn_->setEnabled(hasReport && !scanning_);
    if (openSqlBtn_)
        openSqlBtn_->setEnabled(hasCheckedSql && !scanning_);
}

const quesail::ConnectionProfile *PiiCompliancePane::selectedProfile() const {
    if (!connSelect_)
        return nullptr;
    const QString id = connSelect_->currentData().toString();
    if (id.isEmpty())
        return nullptr;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        if (profiles_.at(i).id == id)
            return &profiles_.at(i);
    }
    return nullptr;
}

quesail::DatabaseKind PiiCompliancePane::activeDriverKind() const {
    if (const quesail::ConnectionProfile *p = selectedProfile())
        return p->driver;
    return quesail::DatabaseKind::SQLite;
}

quesail::ComplianceScanOptions PiiCompliancePane::collectScanOptions() const {
    quesail::ComplianceScanOptions opts;
    opts.sampleRowsPerTable = sampleRowsSpin_ ? sampleRowsSpin_->value() : 100;
    opts.maxTables = maxTablesSpin_ ? maxTablesSpin_->value() : 200;
    opts.scanPii = scanPiiCheck_ ? scanPiiCheck_->isChecked() : true;
    opts.scanSecrets = scanSecretsCheck_ ? scanSecretsCheck_->isChecked() : true;
    opts.ignorePlaceholderEmails = ignorePlaceholderEmailsCheck_ ? ignorePlaceholderEmailsCheck_->isChecked() : true;
    opts.ignorePasswordHashes = ignorePasswordHashesCheck_ ? ignorePasswordHashesCheck_->isChecked() : true;
    opts.customRegex = customRegexInput_ ? customRegexInput_->text().trimmed() : QString();
    return opts;
}

void PiiCompliancePane::startScan() {
    const quesail::ConnectionProfile *srcProfile = selectedProfile();
    if (!srcProfile) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请先选择有效的数据库连接")));
        return;
    }

    quesail::ConnectionProfile profile = *srcProfile;
    const QString dbOverride = dbInput_ ? dbInput_->currentText().trimmed() : QString();
    if (!dbOverride.isEmpty())
        profile.database = dbOverride;
    database = profile.database;
    profileId = profile.id;

    const QString schemaFilter = schemaInput_ ? schemaInput_->currentText().trimmed() : QString();
    const quesail::ComplianceScanOptions options = collectScanOptions();

    if (scanCancel_)
        scanCancel_->store(true);
    scanCancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = scanCancel_;
    const quint64 gen = ++scanGen_;

    scanning_ = true;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在连接并执行只读排雷扫描")));
    updateActionStates();

    QPointer<PiiCompliancePane> self(this);
    quesail::ui::startGuardedRunnable(
        QThreadPool::globalInstance(),
        "pii_compliance_scan",
        [self, profile, schemaFilter, options, cancel, gen]() mutable {
            quesail::ComplianceScanReport report;
            try {
                std::unique_ptr<quesail::Database> db = quesail::connectDatabase(profile);
                if (!db) {
                    report.error = quesail::trText(QStringLiteral("无法建立数据库连接"));
                    report.connectionLabel = profile.name;
                    report.database = profile.database;
                    report.schema = schemaFilter;
                } else {
                    report = quesail::runPiiComplianceScan(
                        *db,
                        profile,
                        schemaFilter,
                        options,
                        cancel,
                        [self, gen](int done, int total, const QString &tableName) {
                            quesail::ui::postToGui(self, [self, gen, done, total, tableName]() {
                                if (!self || gen != self->scanGen_ || !self->scanning_)
                                    return;
                                self->statusLabel_->setText(
                                    quesail::trText(QStringLiteral("正在扫描 %1/%2：%3"))
                                        .arg(done)
                                        .arg(total)
                                        .arg(tableName));
                            });
                        });
                }
            } catch (const std::exception &ex) {
                report.connectionLabel = profile.name;
                report.database = profile.database;
                report.schema = schemaFilter;
                report.error = QString::fromUtf8(ex.what());
            }

            quesail::ui::postToGui(self, [self, report, gen]() {
                if (!self)
                    return;
                self->applyScanReport(report, gen);
            });
        });
}

void PiiCompliancePane::cancelScan() {
    if (scanCancel_)
        scanCancel_->store(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在取消扫描")));
}

void PiiCompliancePane::applyScanReport(const quesail::ComplianceScanReport &report,
                                        quint64 generation) {
    if (generation != scanGen_)
        return;

    scanning_ = false;
    currentReport_ = report;
    if (findingsModel_)
        findingsModel_->setFindings(report.findings);

    if (!report.error.isEmpty()) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("扫描失败：%1")).arg(report.error), quesail::ui::StatusTone::Error);
    } else if (report.cancelled) {
        quesail::ui::setStatusLabelText(statusLabel_,
            quesail::trText(QStringLiteral("已取消：完成 %1 张表，命中 %2 个风险列"))
                .arg(report.tablesScanned)
                .arg(int(report.findings.size())), quesail::ui::StatusTone::Warning);
    } else {
        statusLabel_->setText(
            quesail::trText(QStringLiteral("扫描完成：共 %1 张表、%2 行抽样，命中 %3 个风险项"))
                .arg(report.tablesScanned)
                .arg(report.rowsSampled)
                .arg(int(report.findings.size())));
        if (const auto *prof = selectedProfile())
            emit complianceReportReady(prof->id, report);
    }

    updateKpiCards();
    updateSqlPreview();
    updateActionStates();
}

void PiiCompliancePane::onRiskFilterChanged() {
    if (!findingsModel_ || !riskFilterSelect_)
        return;
    findingsModel_->setRiskFilter(riskFilterSelect_->currentData().toInt());
}

void PiiCompliancePane::exportMarkdown() {
    if (currentReport_.generatedAtIso.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出 Markdown 合规报告")),
        QStringLiteral("pii-compliance-report.md"),
        QStringLiteral("Markdown (*.md);;All Files (*)"));
    if (path.isEmpty())
        return;
    writeUtf8ReportFile(this,
                        path,
                        quesail::renderComplianceReportMarkdown(currentReport_),
                        quesail::trText(QStringLiteral("导出成功")));
}

void PiiCompliancePane::exportJson() {
    if (currentReport_.generatedAtIso.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出 JSON 合规报告")),
        QStringLiteral("pii-compliance-report.json"),
        QStringLiteral("JSON (*.json);;All Files (*)"));
    if (path.isEmpty())
        return;
    writeUtf8ReportFile(this,
                        path,
                        quesail::renderComplianceReportJson(currentReport_),
                        quesail::trText(QStringLiteral("导出成功")));
}

void PiiCompliancePane::openSelectedSqlInEditor() {
    const QString sql = sqlPreviewEdit_ ? sqlPreviewEdit_->toPlainText().trimmed() : QString();
    if (sql.isEmpty())
        return;
    emit openSqlInEditor(sql,
                         connSelect_ ? connSelect_->currentData().toString() : profileId,
                         dbInput_ ? dbInput_->currentText().trimmed() : database,
                         schemaInput_ ? schemaInput_->currentText().trimmed() : initialSchema_);
}
