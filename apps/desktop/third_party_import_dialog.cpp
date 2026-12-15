#include "third_party_import_dialog.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <utility>

namespace quesail::ui {
namespace {

constexpr qint64 maxImportConfigBytes = 16 * 1024 * 1024;

void applyBadgeStyle(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QString endpointDisplay(const quesail::ConnectionProfile &profile) {
    if (quesail::isFileDatabase(profile.driver) || profile.h2File)
        return QStringLiteral("本地文件");
    if (profile.host.isEmpty())
        return {};
    return profile.port > 0
        ? QStringLiteral("%1:%2").arg(profile.host).arg(profile.port)
        : profile.host;
}

} // namespace

class ThirdPartyImportDialog::PreviewModel final : public QAbstractTableModel {
public:
    explicit PreviewModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setItems(QVector<quesail::ThirdPartyImportItem> items) {
        beginResetModel();
        items_ = std::move(items);
        endResetModel();
    }

    const QVector<quesail::ThirdPartyImportItem> &items() const { return items_; }

    void setAllChecked(bool checked) {
        if (items_.isEmpty())
            return;
        for (auto &item : items_) {
            if (item.profile.driver != quesail::DatabaseKind::Unknown)
                item.selected = checked;
            else if (!checked)
                item.selected = false;
        }
        emit dataChanged(index(0, 0), index(items_.size() - 1, 0), {Qt::CheckStateRole});
    }

    int selectedCount() const {
        return static_cast<int>(std::count_if(items_.cbegin(), items_.cend(), [](const auto &item) {
            return item.selected;
        }));
    }

    int duplicateCount() const {
        return static_cast<int>(std::count_if(items_.cbegin(), items_.cend(), [](const auto &item) {
            return !item.duplicateOfId.isEmpty();
        }));
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : items_.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 8;
    }

    Qt::ItemFlags flags(const QModelIndex &idx) const override {
        if (!idx.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (idx.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("导入"));
        case 1:
            return quesail::trText(QStringLiteral("名称"));
        case 2:
            return quesail::trText(QStringLiteral("类型"));
        case 3:
            return quesail::trText(QStringLiteral("主机:端口"));
        case 4:
            return quesail::trText(QStringLiteral("库名"));
        case 5:
            return quesail::trText(QStringLiteral("环境"));
        case 6:
            return quesail::trText(QStringLiteral("分组"));
        case 7:
            return quesail::trText(QStringLiteral("冲突/提示"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &idx, int role = Qt::DisplayRole) const override {
        if (!idx.isValid() || idx.row() < 0 || idx.row() >= items_.size())
            return {};
        const auto &item = items_.at(idx.row());
        const auto &profile = item.profile;

        if (idx.column() == 0) {
            if (role == Qt::CheckStateRole)
                return item.selected ? Qt::Checked : Qt::Unchecked;
            if (role == Qt::TextAlignmentRole)
                return Qt::AlignCenter;
            return {};
        }

        if (role == Qt::DisplayRole) {
            switch (idx.column()) {
            case 1:
                return profile.name;
            case 2:
                return quesail::databaseKindName(profile.driver);
            case 3:
                return endpointDisplay(profile);
            case 4:
                return profile.database;
            case 5:
                return quesail::connectionEnvironmentLabel(profile.environment);
            case 6:
                return item.groupName.isEmpty() ? QStringLiteral("默认") : item.groupName;
            case 7: {
                QStringList notes;
                if (!item.duplicateOfId.isEmpty())
                    notes << QStringLiteral("与已有连接重复");
                if (profile.ssh.enabled)
                    notes << QStringLiteral("含 SSH 隧道");
                if (!item.warning.isEmpty())
                    notes << item.warning;
                return notes.join(QStringLiteral(" · "));
            }
            default:
                return {};
            }
        }

        if (role == Qt::DecorationRole && idx.column() == 2)
            return connectionListIcon(profile.driver);

        if (role == Qt::ToolTipRole) {
            QStringList tips;
            tips << QStringLiteral("%1 (%2)").arg(profile.name, quesail::databaseKindName(profile.driver));
            if (!item.sourceFormat.isEmpty())
                tips << quesail::trText(QStringLiteral("来源：%1")).arg(item.sourceFormat);
            if (!item.warning.isEmpty())
                tips << item.warning;
            return tips.join(QLatin1Char('\n'));
        }

        if (role == Qt::ForegroundRole && idx.column() == 7) {
            const auto p = themePalette(currentThemeMode());
            if (!item.duplicateOfId.isEmpty() || !item.warning.isEmpty())
                return QColor(p.warning);
            return QColor(p.textMuted);
        }

        return {};
    }

    bool setData(const QModelIndex &idx, const QVariant &value, int role = Qt::EditRole) override {
        if (!idx.isValid() || idx.row() < 0 || idx.row() >= items_.size())
            return false;
        if (idx.column() == 0 && role == Qt::CheckStateRole) {
            const bool checked = (value.toInt() == Qt::Checked);
            if (items_[idx.row()].selected == checked)
                return false;
            items_[idx.row()].selected = checked;
            emit dataChanged(idx, idx, {Qt::CheckStateRole});
            return true;
        }
        return false;
    }

private:
    QVector<quesail::ThirdPartyImportItem> items_;
};

ThirdPartyImportDialog::ThirdPartyImportDialog(const quesail::WorkspaceProfiles &existing, QWidget *parent)
    : Dialog(parent), existing_(existing) {
    setObjectName(QStringLiteral("thirdPartyImportDialog"));
    setWindowTitle(QStringLiteral("导入第三方客户端连接"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(920, 600);
    setMinimumSize(760, 480);

    const auto palette = themePalette(currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 14);
    root->setSpacing(12);

    // 1. File chooser & format detection card
    auto *sourceCard = new QFrame(this);
    styleCardPanel(sourceCard);
    auto *sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(14, 12, 14, 12);
    sourceLayout->setSpacing(10);

    auto *fileRow = new QHBoxLayout;
    fileRow->setContentsMargins(0, 0, 0, 0);
    fileRow->setSpacing(10);

    chooseButton_ = new PushButton(QStringLiteral("选择配置文件"), sourceCard);
    chooseButton_->setObjectName(QStringLiteral("chooseThirdPartyConfigButton"));

    filePathLabel_ = new QLabel(QStringLiteral("尚未选择配置文件（支持 Navicat .ncx、DBeaver data-sources.json、DataGrip dataSources.xml、TablePlus Connections.plist）"), sourceCard);
    filePathLabel_->setObjectName(QStringLiteral("thirdPartyFilePathLabel"));
    filePathLabel_->setTextFormat(Qt::PlainText);
    filePathLabel_->setWordWrap(false);
    filePathLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    filePathLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(palette.textSecondary));

    auto *formatLabel = new QLabel(QStringLiteral("客户端格式"), sourceCard);
    formatLabel->setTextFormat(Qt::PlainText);

    formatSelect_ = new Select(sourceCard);
    formatSelect_->setObjectName(QStringLiteral("thirdPartyFormatSelect"));
    formatSelect_->addItem(QStringLiteral("自动识别"), static_cast<int>(quesail::ThirdPartyClientKind::Auto));
    formatSelect_->addItem(QStringLiteral("Navicat (.ncx)"), static_cast<int>(quesail::ThirdPartyClientKind::Navicat));
    formatSelect_->addItem(QStringLiteral("DBeaver (data-sources.json)"), static_cast<int>(quesail::ThirdPartyClientKind::DBeaver));
    formatSelect_->addItem(QStringLiteral("DataGrip (dataSources.xml)"), static_cast<int>(quesail::ThirdPartyClientKind::DataGrip));
    formatSelect_->addItem(QStringLiteral("TablePlus (.plist)"), static_cast<int>(quesail::ThirdPartyClientKind::TablePlus));
    formatSelect_->addItem(QStringLiteral("Another Redis Desktop Manager (JSON)"),
                           static_cast<int>(quesail::ThirdPartyClientKind::AnotherRedisDesktop));

    detectedBadge_ = makeBadgeLabel(QStringLiteral("未检测"), QStringLiteral("neutral"), sourceCard);
    detectedBadge_->setObjectName(QStringLiteral("thirdPartyDetectedBadge"));

    fileRow->addWidget(chooseButton_);
    fileRow->addWidget(filePathLabel_, 1);
    fileRow->addWidget(formatLabel);
    fileRow->addWidget(formatSelect_);
    fileRow->addWidget(detectedBadge_);
    sourceLayout->addLayout(fileRow);

    // 2. Conflict policy & bulk selection row
    auto *policyRow = new QHBoxLayout;
    policyRow->setContentsMargins(0, 0, 0, 0);
    policyRow->setSpacing(10);

    auto *conflictLabel = new QLabel(QStringLiteral("冲突策略"), sourceCard);
    conflictLabel->setTextFormat(Qt::PlainText);

    conflictSelect_ = new Select(sourceCard);
    conflictSelect_->setObjectName(QStringLiteral("thirdPartyConflictSelect"));
    conflictSelect_->addItem(QStringLiteral("跳过同名连接"), static_cast<int>(quesail::ImportConflictPolicy::Skip));
    conflictSelect_->addItem(QStringLiteral("重命名保留两者"), static_cast<int>(quesail::ImportConflictPolicy::Rename));
    conflictSelect_->addItem(QStringLiteral("覆盖已有连接"), static_cast<int>(quesail::ImportConflictPolicy::Overwrite));

    selectAllButton_ = new PushButton(QStringLiteral("全选"), sourceCard);
    selectAllButton_->setObjectName(QStringLiteral("thirdPartySelectAllButton"));
    clearAllButton_ = new PushButton(QStringLiteral("全不选"), sourceCard);
    clearAllButton_->setObjectName(QStringLiteral("thirdPartyClearAllButton"));

    summaryLabel_ = new QLabel(QStringLiteral("请选择配置文件以预览可导入连接"), sourceCard);
    summaryLabel_->setObjectName(QStringLiteral("thirdPartySummaryLabel"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    summaryLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(palette.textSecondary));

    policyRow->addWidget(conflictLabel);
    policyRow->addWidget(conflictSelect_);
    policyRow->addSpacing(8);
    policyRow->addWidget(selectAllButton_);
    policyRow->addWidget(clearAllButton_);
    policyRow->addStretch();
    policyRow->addWidget(summaryLabel_);
    sourceLayout->addLayout(policyRow);

    root->addWidget(sourceCard);

    // 3. Preview table
    previewModel_ = new PreviewModel(this);
    previewTable_ = new QTableView(this);
    previewTable_->setObjectName(QStringLiteral("thirdPartyPreviewTable"));
    previewTable_->setModel(previewModel_);
    previewTable_->setAlternatingRowColors(true);
    previewTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    previewTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewTable_->setWordWrap(false);
    previewTable_->verticalHeader()->hide();
    previewTable_->verticalHeader()->setDefaultSectionSize(28);

    auto *header = previewTable_->horizontalHeader();
    header->setStretchLastSection(true);
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(0, QHeaderView::Fixed);
    previewTable_->setColumnWidth(0, 44);
    previewTable_->setColumnWidth(1, 145);
    previewTable_->setColumnWidth(2, 120);
    previewTable_->setColumnWidth(3, 150);
    previewTable_->setColumnWidth(4, 110);
    previewTable_->setColumnWidth(5, 64);
    previewTable_->setColumnWidth(6, 95);

    root->addWidget(previewTable_, 1);

    // 4. Warnings banner
    warningsBanner_ = new QLabel(this);
    warningsBanner_->setObjectName(QStringLiteral("thirdPartyWarningsBanner"));
    warningsBanner_->setTextFormat(Qt::PlainText);
    warningsBanner_->setWordWrap(true);
    warningsBanner_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; border-radius:6px; padding:8px 12px; }")
            .arg(palette.badgeTestBg, palette.badgeTestFg));
    warningsBanner_->hide();
    root->addWidget(warningsBanner_);

    // 5. Action buttons
    auto *buttons = new QDialogButtonBox(this);
    importButton_ = new PushButton(QStringLiteral("导入所选连接"), buttons);
    importButton_->setObjectName(QStringLiteral("confirmThirdPartyImportButton"));
    importButton_->setProperty("primary", true);
    importButton_->setDefault(true);
    importButton_->setEnabled(false);

    cancelButton_ = new PushButton(QStringLiteral("取消"), buttons);
    cancelButton_->setObjectName(QStringLiteral("cancelThirdPartyImportButton"));

    buttons->addButton(importButton_, QDialogButtonBox::AcceptRole);
    buttons->addButton(cancelButton_, QDialogButtonBox::RejectRole);
    root->addWidget(buttons);

    connect(chooseButton_, &QPushButton::clicked, this, &ThirdPartyImportDialog::chooseConfigFile);
    connect(formatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!currentFilePath_.isEmpty())
            startLoadFile(currentFilePath_, !cachedBytes_.isEmpty());
    });
    connect(selectAllButton_, &QPushButton::clicked, this, [this] { setAllSelected(true); });
    connect(clearAllButton_, &QPushButton::clicked, this, [this] { setAllSelected(false); });
    connect(previewModel_, &QAbstractItemModel::dataChanged, this, [this] { updateSummaryAndControls(); });
    connect(previewModel_, &QAbstractItemModel::modelReset, this, [this] { updateSummaryAndControls(); });
    connect(previewTable_, &QTableView::clicked, this, [this](const QModelIndex &idx) {
        if (!idx.isValid() || idx.column() != 0)
            return;
        const auto current = previewModel_->data(idx, Qt::CheckStateRole).toInt();
        previewModel_->setData(idx, current == Qt::Checked ? Qt::Unchecked : Qt::Checked, Qt::CheckStateRole);
    });
    connect(importButton_, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);

    updateSummaryAndControls();
}

ThirdPartyImportDialog::~ThirdPartyImportDialog() = default;

quesail::ThirdPartyImportPlan ThirdPartyImportDialog::selectedPlan() const {
    auto result = plan_;
    result.items = previewModel_->items();
    return result;
}

quesail::ImportConflictPolicy ThirdPartyImportDialog::conflictPolicy() const {
    return static_cast<quesail::ImportConflictPolicy>(conflictSelect_->currentData().toInt());
}

void ThirdPartyImportDialog::chooseConfigFile() {
    const auto path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("选择第三方客户端配置文件"),
        quesail::ui::defaultOpenDirectory(this, currentFilePath_),
        QStringLiteral("支持的配置 (*.ncx *.json *.xml *.plist);;Navicat (*.ncx);;DBeaver (*.json);;DataGrip (*.xml);;TablePlus (*.plist);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    cachedBytes_.clear();
    startLoadFile(path, false);
}

void ThirdPartyImportDialog::startLoadFile(const QString &filePath, bool useCachedBytes) {
    const quint64 generation = ++loadGeneration_;
    loading_ = true;
    currentFilePath_ = filePath;

    const auto forced = static_cast<quesail::ThirdPartyClientKind>(formatSelect_->currentData().toInt());
    const auto hint = QFileInfo(filePath).fileName();
    const auto bytesCopy = useCachedBytes ? cachedBytes_ : QByteArray{};
    const auto existingCopy = existing_;

    chooseButton_->setEnabled(false);
    formatSelect_->setEnabled(false);
    importButton_->setEnabled(false);
    filePathLabel_->setText(filePath);
    filePathLabel_->setToolTip(filePath);
    summaryLabel_->setText(QStringLiteral("正在解析配置文件"));

    auto result = std::make_shared<LoadResult>();
    auto *thread = quesail::ui::createGuardedThread(
        "third-party-import",
        [filePath, hint, bytesCopy, useCachedBytes, existingCopy, forced, result] {
            QByteArray data = bytesCopy;
            if (!useCachedBytes) {
                QFile file(filePath);
                if (!file.open(QIODevice::ReadOnly)) {
                    result->error = quesail::trText(QStringLiteral("无法打开配置文件：%1")).arg(file.errorString());
                    return;
                }
                data = file.read(maxImportConfigBytes + 1);
                if (file.error() != QFileDevice::NoError) {
                    result->error = quesail::trText(QStringLiteral("无法读取配置文件：%1")).arg(file.errorString());
                    return;
                }
                if (data.size() > maxImportConfigBytes) {
                    result->error = QStringLiteral("配置文件超过 16 MiB 限制，无法导入。");
                    return;
                }
            }
            result->bytes = data;
            result->plan = quesail::parseThirdPartyConnections(data, hint, existingCopy, forced);
        },
        [result](const QString &err) { result->error = err; });

    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, generation, filePath, useCachedBytes, result] {
        if (generation != loadGeneration_)
            return;
        applyLoadResult(filePath, *result, !useCachedBytes);
    });
    thread->start();
}

void ThirdPartyImportDialog::applyLoadResult(const QString &filePath, const LoadResult &result, bool updatedBytes) {
    loading_ = false;
    chooseButton_->setEnabled(true);
    formatSelect_->setEnabled(true);

    if (!result.error.isEmpty()) {
        plan_ = {};
        previewModel_->setItems({});
        updateDetectedBadge();
        updateWarningsBanner();
        updateSummaryAndControls();
        MessageDialog::warning(this, QStringLiteral("读取配置文件失败"), result.error);
        return;
    }

    if (updatedBytes)
        cachedBytes_ = result.bytes;
    currentFilePath_ = filePath;
    plan_ = result.plan;
    previewModel_->setItems(plan_.items);
    updateDetectedBadge();
    updateWarningsBanner();
    updateSummaryAndControls();
}

void ThirdPartyImportDialog::setAllSelected(bool checked) {
    previewModel_->setAllChecked(checked);
    updateSummaryAndControls();
}

void ThirdPartyImportDialog::updateSummaryAndControls() {
    const int total = previewModel_->rowCount();
    const int selected = previewModel_->selectedCount();
    const int duplicates = previewModel_->duplicateCount();

    selectAllButton_->setEnabled(!loading_ && total > 0);
    clearAllButton_->setEnabled(!loading_ && total > 0);
    importButton_->setEnabled(!loading_ && selected > 0);

    if (loading_)
        return;

    if (currentFilePath_.isEmpty()) {
        summaryLabel_->setText(QStringLiteral("请选择配置文件以预览可导入连接"));
        return;
    }

    if (total == 0) {
        summaryLabel_->setText(QStringLiteral("未发现可导入连接"));
        return;
    }

    auto summary = quesail::trText(QStringLiteral("共 %1 项，已选 %2 项")).arg(total).arg(selected);
    if (duplicates > 0)
        summary += quesail::trText(QStringLiteral("（%1 项与已有连接冲突）")).arg(duplicates);
    summaryLabel_->setText(summary);
}

void ThirdPartyImportDialog::updateDetectedBadge() {
    if (currentFilePath_.isEmpty()) {
        applyBadgeStyle(detectedBadge_, QStringLiteral("未检测"), QStringLiteral("neutral"));
        return;
    }
    if (plan_.detectedFormat == quesail::ThirdPartyClientKind::Auto) {
        applyBadgeStyle(detectedBadge_, QStringLiteral("未识别格式"), QStringLiteral("warning"));
        return;
    }
    applyBadgeStyle(detectedBadge_, quesail::thirdPartyClientName(plan_.detectedFormat), QStringLiteral("dev"));
}

void ThirdPartyImportDialog::updateWarningsBanner() {
    QStringList lines = plan_.warnings;
    const bool hasStrippedSecret = std::any_of(plan_.items.cbegin(), plan_.items.cend(), [](const auto &item) {
        return item.warning.contains(QStringLiteral("剥离"));
    });
    if (hasStrippedSecret) {
        const auto securityNote =
            QStringLiteral("安全提示：导入过程中已自动剥离源文件中的密码和私钥口令，导入后请按提示重新输入。");
        if (!lines.contains(securityNote))
            lines.prepend(securityNote);
    }

    if (lines.isEmpty()) {
        warningsBanner_->clear();
        warningsBanner_->hide();
    } else {
        warningsBanner_->setText(lines.join(QLatin1Char('\n')));
        warningsBanner_->show();
    }
}

} // namespace quesail::ui
